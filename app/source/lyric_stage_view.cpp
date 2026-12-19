#include "folia/app/lyric_stage_view.hpp"
#include "folia/app/ui_theme.hpp"
#include "folia/app/vector_icons.hpp"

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

void stepDampedSpring2d(float& x, float& v, float target, float stiffness, float damping, float dt) {
    const float h = dt * 0.5f;
    for (int s = 0; s < 2; ++s) {
        const float a = stiffness * (target - x) - damping * v;
        v += a * h;
        x += v * h;
    }
}

void setBeam(
    LumiereLightFieldParams& p,
    int idx,
    float ox, float oy,
    float dx, float dy,
    float spread, float softness, float range, float intensity,
    float r, float g, float b,
    float streaks = 0.38f,
    float goboType = 0.0f,
    float goboFreq = 12.0f,
    float dispersion = 0.0f) {
    if (idx < 0 || idx >= LumiereLightFieldParams::kMaxBeams) return;
    const float len = std::max(0.0001f, std::sqrt(dx * dx + dy * dy));
    auto& bm = p.beams[static_cast<std::size_t>(idx)];
    bm.ox = ox;
    bm.oy = oy;
    bm.dx = dx / len;
    bm.dy = dy / len;
    bm.spread = spread;
    bm.softness = softness;
    bm.range = range;
    bm.intensity = intensity;
    bm.r = r;
    bm.g = g;
    bm.b = b;
    bm.streaks = streaks;
    bm.goboType = goboType;
    bm.goboFreq = goboFreq;
    bm.dispersion = dispersion;
    if (idx + 1 > p.beamCount) p.beamCount = idx + 1;
}

// Compiles one of the 10 upstream folia-major Lumiere optical rigs into GPU shader uniforms
LumiereLightFieldParams buildLumiereRigParams(
    LumiereRigKind rig,
    float timeSec,
    const ThemePalette& pal,
    float bass,
    float treble,
    float beat,
    bool isChorus,
    bool inInterlude) {
    LumiereLightFieldParams p;
    p.timeSec = timeSec;
    p.bassEnergy = bass;
    p.trebleEnergy = treble;
    p.beatImpact = beat;
    p.isDaylight = pal.isDaylight;
    p.shieldX = 0.50f;
    p.shieldY = 0.50f;
    p.shieldHalfW = 0.30f;
    p.shieldHalfH = 0.14f;
    p.shieldStrength = inInterlude ? 0.14f : 0.42f;
    p.opacity = isChorus ? 0.96f : 0.88f;

    const NVGcolor gold = foliaGold(pal, 1.0f);
    const NVGcolor sky  = foliaSky(pal, 1.0f);
    const float c1r = std::clamp(gold.r * 0.72f + 0.28f, 0.0f, 1.0f);
    const float c1g = std::clamp(gold.g * 0.72f + 0.24f, 0.0f, 1.0f);
    const float c1b = std::clamp(gold.b * 0.65f + 0.18f, 0.0f, 1.0f);
    const float c2r = std::clamp(sky.r * 0.70f + pal.orbHighlight.r * 0.30f, 0.0f, 1.0f);
    const float c2g = std::clamp(sky.g * 0.70f + pal.orbHighlight.g * 0.30f, 0.0f, 1.0f);
    const float c2b = std::clamp(sky.b * 0.75f + pal.orbHighlight.b * 0.25f, 0.0f, 1.0f);
    const float sway = std::sin(timeSec * 0.38f) * 0.14f;
    const float sway2 = std::cos(timeSec * 0.31f + 1.1f) * 0.14f;
    const float energyBoost = (isChorus ? 1.16f : 1.0f) + beat * 0.24f;

    switch (rig) {
        case LumiereRigKind::Astral:
            p.fogDensity = 0.50f;
            p.glareX = 0.16f; p.glareY = 0.04f;
            p.glareStrength = 0.55f; p.anamorphicStrength = 0.42f;
            setBeam(p, 0, 0.12f, -0.06f, 0.48f + sway * 0.5f, 0.88f, 0.24f, 0.44f, 1.45f, 0.88f * energyBoost, c1r, c1g, c1b, 0.48f);
            setBeam(p, 1, 0.88f, -0.06f, -0.44f + sway2 * 0.5f, 0.90f, 0.22f, 0.48f, 1.38f, 0.74f * energyBoost, c2r, c2g, c2b, 0.42f);
            setBeam(p, 2, 0.50f + sway * 0.3f, -0.08f, 0.05f, 1.0f, 0.16f, 0.40f, 1.30f, 0.58f * energyBoost, 0.96f, 0.94f, 0.88f, 0.32f);
            break;

        case LumiereRigKind::Prism:
            p.fogDensity = 0.44f;
            p.glareX = 0.50f; p.glareY = 0.02f;
            p.glareStrength = 0.68f; p.anamorphicStrength = 0.62f;
            for (int i = 0; i < 5; ++i) {
                const float f = (static_cast<float>(i) - 2.0f) * 0.26f + sway * 0.35f;
                const float rCol = (i <= 1) ? 1.0f : (i == 2 ? 0.98f : 0.48f);
                const float gCol = (i == 1 || i == 2) ? 0.88f : (i == 3 ? 0.92f : 0.62f);
                const float bCol = (i >= 3) ? 1.0f : (i == 2 ? 0.90f : 0.42f);
                setBeam(p, i, 0.50f, -0.04f, f, 0.96f, 0.13f, 0.36f, 1.42f, (0.64f - std::abs(f) * 0.20f) * energyBoost,
                        rCol, gCol, bCol, 0.44f, 0.0f, 12.0f, 0.88f);
            }
            break;

        case LumiereRigKind::Caustic:
            p.fogDensity = 0.42f;
            p.causticStrength = 0.92f;
            p.glareX = 0.52f; p.glareY = 0.05f;
            p.glareStrength = 0.42f; p.anamorphicStrength = 0.24f;
            setBeam(p, 0, 0.28f, -0.06f, 0.22f + sway * 0.4f, 0.97f, 0.28f, 0.54f, 1.40f, 0.72f * energyBoost, 0.54f, 0.90f, 0.98f, 0.62f);
            setBeam(p, 1, 0.54f, -0.06f, -0.06f + sway2 * 0.3f, 0.99f, 0.24f, 0.50f, 1.42f, 0.68f * energyBoost, c1r, c1g, 0.88f, 0.55f);
            setBeam(p, 2, 0.78f, -0.06f, -0.26f + sway * 0.3f, 0.96f, 0.25f, 0.52f, 1.35f, 0.60f * energyBoost, c2r, 0.92f, 0.96f, 0.50f);
            break;

        case LumiereRigKind::Wave:
            p.fogDensity = 0.46f;
            p.waveStrength = 0.90f;
            p.waveX = 0.50f + sway * 0.12f;
            p.waveY = 0.48f;
            p.glareX = 0.50f; p.glareY = 0.48f;
            p.glareStrength = 0.44f; p.anamorphicStrength = 0.68f;
            setBeam(p, 0, -0.06f, 0.48f, 0.98f, -0.08f + sway * 0.5f, 0.26f, 0.48f, 1.45f, 0.78f * energyBoost, c2r, c2g, c2b, 0.36f, 0.0f, 12.0f, 0.35f);
            setBeam(p, 1, 1.06f, 0.48f, -0.98f, 0.08f - sway2 * 0.5f, 0.26f, 0.48f, 1.45f, 0.76f * energyBoost, c1r, c1g, c1b, 0.36f, 0.0f, 12.0f, 0.35f);
            break;

        case LumiereRigKind::Stage:
            p.fogDensity = 0.56f;
            p.glareX = 0.50f; p.glareY = 0.02f;
            p.glareStrength = 0.66f; p.anamorphicStrength = 0.74f;
            setBeam(p, 0, 0.14f, -0.05f, 0.34f + std::sin(timeSec * 0.85f) * 0.22f, 0.92f, 0.16f, 0.32f, 1.45f, 0.84f * energyBoost, c1r, c1g, c1b, 0.55f);
            setBeam(p, 1, 0.38f, -0.05f, 0.10f - std::sin(timeSec * 0.72f) * 0.18f, 0.98f, 0.15f, 0.34f, 1.42f, 0.76f * energyBoost, c2r, c2g, c2b, 0.48f);
            setBeam(p, 2, 0.62f, -0.05f, -0.10f + std::cos(timeSec * 0.78f) * 0.18f, 0.98f, 0.15f, 0.34f, 1.42f, 0.76f * energyBoost, c2r, c2g, c2b, 0.48f);
            setBeam(p, 3, 0.86f, -0.05f, -0.34f - std::sin(timeSec * 0.85f) * 0.22f, 0.92f, 0.16f, 0.32f, 1.45f, 0.84f * energyBoost, c1r, c1g, c1b, 0.55f);
            break;

        case LumiereRigKind::Botany:
            p.fogDensity = 0.52f;
            p.glareX = 0.10f; p.glareY = 0.06f;
            p.glareStrength = 0.48f; p.anamorphicStrength = 0.26f;
            setBeam(p, 0, 0.06f, -0.04f, 0.56f + sway * 0.22f, 0.82f, 0.34f, 0.42f, 1.55f, 0.92f * energyBoost, 1.0f, 0.88f, 0.58f, 0.42f, 1.0f, 13.0f, 0.10f);
            setBeam(p, 1, 0.26f, -0.06f, 0.48f + sway2 * 0.18f, 0.87f, 0.30f, 0.46f, 1.48f, 0.74f * energyBoost, 0.86f, 0.96f, 0.74f, 0.38f, 1.0f, 17.0f, 0.08f);
            setBeam(p, 2, 0.72f, -0.06f, -0.22f, 0.97f, 0.28f, 0.58f, 1.25f, 0.44f * energyBoost, c1r, c1g, c1b, 0.26f, 2.0f, 9.0f, 0.0f);
            break;

        case LumiereRigKind::Zenith:
            p.fogDensity = 0.54f;
            p.glareX = 0.50f; p.glareY = 0.01f;
            p.glareStrength = 0.80f; p.anamorphicStrength = 0.78f;
            setBeam(p, 0, 0.50f, -0.06f, sway * 0.18f, 1.0f, 0.22f, 0.40f, 1.55f, 1.02f * energyBoost, 1.0f, 0.95f, 0.82f, 0.58f, 0.0f, 12.0f, 0.22f);
            setBeam(p, 1, 0.50f, -0.06f, sway * 0.18f, 1.0f, 0.44f, 0.68f, 1.40f, 0.52f * energyBoost, c2r, c2g, c2b, 0.28f);
            break;

        case LumiereRigKind::Optics:
            p.fogDensity = 0.38f;
            p.glareX = 0.50f; p.glareY = 0.46f;
            p.glareStrength = 0.46f; p.anamorphicStrength = 0.54f;
            setBeam(p, 0, 0.04f, 0.04f, 0.72f, 0.68f + sway * 0.25f, 0.14f, 0.28f, 1.48f, 0.76f * energyBoost, c2r, c2g, c2b, 0.30f, 0.0f, 12.0f, 0.55f);
            setBeam(p, 1, 0.96f, 0.04f, -0.72f, 0.68f - sway * 0.25f, 0.14f, 0.28f, 1.48f, 0.76f * energyBoost, c1r, c1g, c1b, 0.30f, 0.0f, 12.0f, 0.55f);
            setBeam(p, 2, 0.06f, 0.94f, 0.72f, -0.68f + sway2 * 0.2f, 0.13f, 0.34f, 1.38f, 0.52f * energyBoost, c1r, c1g, c1b, 0.26f, 0.0f, 12.0f, 0.42f);
            setBeam(p, 3, 0.94f, 0.94f, -0.72f, -0.68f - sway2 * 0.2f, 0.13f, 0.34f, 1.38f, 0.52f * energyBoost, c2r, c2g, c2b, 0.26f, 0.0f, 12.0f, 0.42f);
            break;

        case LumiereRigKind::Lattice:
            p.fogDensity = 0.46f;
            p.glareX = 0.84f; p.glareY = 0.06f;
            p.glareStrength = 0.50f; p.anamorphicStrength = 0.34f;
            setBeam(p, 0, 0.86f, -0.04f, -0.52f + sway * 0.18f, 0.85f, 0.34f, 0.38f, 1.56f, 0.92f * energyBoost, c1r, c1g, c1b, 0.32f, 3.0f, 11.0f, 0.15f);
            setBeam(p, 1, 0.20f, -0.06f, 0.32f + sway2 * 0.16f, 0.95f, 0.28f, 0.46f, 1.42f, 0.64f * energyBoost, c2r, c2g, c2b, 0.36f, 2.0f, 10.0f, 0.10f);
            break;

        case LumiereRigKind::Motes:
        case LumiereRigKind::Count:
            p.fogDensity = 0.62f;
            p.glareX = 0.50f; p.glareY = 0.16f;
            p.glareStrength = 0.52f; p.anamorphicStrength = 0.32f;
            setBeam(p, 0, 0.22f, -0.06f, 0.28f + sway * 0.3f, 0.95f, 0.36f, 0.62f, 1.45f, 0.72f * energyBoost, c1r, c1g, c1b, 0.30f);
            setBeam(p, 1, 0.78f, -0.06f, -0.28f + sway2 * 0.3f, 0.95f, 0.36f, 0.62f, 1.45f, 0.68f * energyBoost, c2r, c2g, c2b, 0.30f);
            break;
    }
    return p;
}

float sampleBeamIllumination(const LumiereLightFieldParams& p, float u, float v, float aspect) {
    float lum = 0.0f;
    for (int i = 0; i < p.beamCount; ++i) {
        const auto& bm = p.beams[static_cast<std::size_t>(i)];
        const float rx = (u - bm.ox) * aspect;
        const float ry = (v - bm.oy);
        float dx = bm.dx * aspect;
        float dy = bm.dy;
        const float dl = std::max(0.0001f, std::sqrt(dx * dx + dy * dy));
        dx /= dl;
        dy /= dl;
        const float along = rx * dx + ry * dy;
        if (along <= 0.0f) continue;
        const float perp = std::fabs(rx * (-dy) + ry * dx);
        const float halfW = std::max(0.025f, along * bm.spread + 0.02f);
        const float ang = perp / halfW;
        if (ang >= 1.25f) continue;
        const float cone = 1.0f - smoothstep01(std::max(0.05f, 1.0f - bm.softness), 1.22f, ang);
        const float atten = std::exp(-along * (1.35f / std::max(0.3f, bm.range)));
        lum += cone * atten * bm.intensity;
    }
    return std::clamp(lum, 0.0f, 1.4f);
}

void drawLumiereLineart(
    NVGcontext* vg,
    float w,
    float h,
    LumiereRigKind rig,
    float timeSec,
    const ThemePalette& pal,
    float bass,
    float beat) {
    nvgSave(vg);
    const NVGcolor gold = foliaGold(pal, 1.0f);
    const NVGcolor lineCol = pal.isDaylight
        ? nvgRGBAf(0.16f, 0.24f, 0.38f, 0.16f + bass * 0.08f)
        : nvgRGBAf(gold.r * 0.7f + 0.3f, gold.g * 0.7f + 0.3f, gold.b * 0.6f + 0.4f, 0.16f + bass * 0.10f + beat * 0.08f);
    const float cx = w * 0.50f;
    const float cy = h * 0.47f;
    const float baseR = std::min(w, h) * (0.31f + bass * 0.018f);

    nvgStrokeColor(vg, lineCol);
    nvgStrokeWidth(vg, 1.0f);

    if (rig == LumiereRigKind::Prism) {
        nvgSave(vg);
        nvgTranslate(vg, cx, cy);
        nvgRotate(vg, std::sin(timeSec * 0.18f) * 0.06f);
        nvgBeginPath(vg);
        nvgMoveTo(vg, 0.0f, -baseR * 0.92f);
        nvgLineTo(vg, baseR * 0.98f, baseR * 0.68f);
        nvgLineTo(vg, -baseR * 0.98f, baseR * 0.68f);
        nvgClosePath(vg);
        nvgStroke(vg);

        nvgBeginPath(vg);
        nvgMoveTo(vg, -w * 0.34f, -baseR * 0.08f);
        nvgLineTo(vg, 0.0f, -baseR * 0.08f);
        nvgLineTo(vg, w * 0.34f, -baseR * 0.30f);
        nvgMoveTo(vg, 0.0f, -baseR * 0.08f);
        nvgLineTo(vg, w * 0.34f, baseR * 0.18f);
        nvgStroke(vg);
        nvgRestore(vg);
    } else if (rig == LumiereRigKind::Optics || rig == LumiereRigKind::Zenith) {
        for (int k = 0; k < 3; ++k) {
            const float r = baseR * (0.58f + static_cast<float>(k) * 0.28f);
            const float rot = timeSec * (k % 2 == 0 ? 0.07f : -0.05f);
            nvgBeginPath(vg);
            nvgArc(vg, cx, cy, r, rot, rot + kPi * 0.68f, NVG_CW);
            nvgStroke(vg);
            nvgBeginPath(vg);
            nvgArc(vg, cx, cy, r, rot + kPi, rot + kPi * 1.68f, NVG_CW);
            nvgStroke(vg);
        }
        nvgBeginPath(vg);
        nvgMoveTo(vg, cx - baseR * 1.28f, cy);
        nvgLineTo(vg, cx - baseR * 0.72f, cy);
        nvgMoveTo(vg, cx + baseR * 0.72f, cy);
        nvgLineTo(vg, cx + baseR * 1.28f, cy);
        nvgStroke(vg);
    } else if (rig == LumiereRigKind::Lattice) {
        nvgBeginPath(vg);
        nvgRect(vg, w * 0.11f, h * 0.14f, w * 0.78f, h * 0.70f);
        nvgMoveTo(vg, w * 0.11f, h * 0.32f);
        nvgLineTo(vg, w * 0.89f, h * 0.32f);
        nvgMoveTo(vg, w * 0.11f, h * 0.68f);
        nvgLineTo(vg, w * 0.89f, h * 0.68f);
        nvgStroke(vg);
    } else {
        nvgBeginPath(vg);
        nvgCircle(vg, cx, cy, baseR);
        nvgStroke(vg);

        nvgSave(vg);
        nvgTranslate(vg, cx, cy);
        nvgRotate(vg, timeSec * 0.04f);
        nvgScale(vg, 1.38f, 0.52f);
        nvgBeginPath(vg);
        nvgCircle(vg, 0.0f, 0.0f, baseR);
        nvgStroke(vg);
        nvgRestore(vg);

        const float oa = timeSec * 0.24f;
        const float ox = cx + std::cos(oa) * baseR;
        const float oy = cy + std::sin(oa) * baseR;
        nvgSave(vg);
        nvgTranslate(vg, ox, oy);
        traceFumeSpark(vg, 14.0f + beat * 8.0f);
        nvgFillColor(vg, nvgRGBAf(gold.r, gold.g, gold.b, 0.42f + beat * 0.30f));
        nvgFill(vg);
        nvgRestore(vg);
    }
    nvgRestore(vg);
}

void drawLumiereStarfallAndMotes(
    NVGcontext* vg,
    float w,
    float h,
    LumiereRigKind rig,
    float timeSec,
    const ThemePalette& pal,
    float beat) {
    nvgSave(vg);
    const NVGcolor gold = foliaGold(pal, 1.0f);
    const NVGcolor sky = foliaSky(pal, 1.0f);
    const int moteCount = (rig == LumiereRigKind::Motes || rig == LumiereRigKind::Botany) ? 34 : 20;

    for (int i = 0; i < moteCount; ++i) {
        const std::uint32_t s = 0x4C554D00u + static_cast<std::uint32_t>(i * 73);
        const float speedX = 7.0f + seededRand(s, 1) * 14.0f;
        const float speedY = 9.0f + seededRand(s, 2) * 16.0f;
        const float mx = std::fmod(seededRand(s, 3) * w + timeSec * speedX, w + 40.0f) - 20.0f;
        const float my = h - std::fmod(seededRand(s, 4) * h + timeSec * speedY, h + 40.0f) + 20.0f;
        const float r = 1.2f + seededRand(s, 5) * 2.4f;
        const float tw = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(timeSec * (1.4f + seededRand(s, 6) * 2.2f) + static_cast<float>(i)));
        const NVGcolor mc = (i % 3 == 0) ? sky : gold;
        const float op = (0.24f + seededRand(s, 7) * 0.42f) * tw * (pal.isDaylight ? 0.55f : 1.0f);

        if (r > 2.2f) {
            NVGpaint halo = nvgRadialGradient(
                vg, mx, my, 0.5f, r * 4.5f,
                nvgRGBAf(mc.r, mc.g, mc.b, op * 0.45f),
                nvgRGBAf(mc.r, mc.g, mc.b, 0.0f));
            nvgBeginPath(vg);
            nvgCircle(vg, mx, my, r * 4.5f);
            nvgFillPaint(vg, halo);
            nvgFill(vg);
        }
        nvgBeginPath(vg);
        nvgCircle(vg, mx, my, r);
        nvgFillColor(vg, nvgRGBAf(mc.r, mc.g, mc.b, op));
        nvgFill(vg);
    }

    if (rig == LumiereRigKind::Astral || rig == LumiereRigKind::Prism ||
        rig == LumiereRigKind::Stage || rig == LumiereRigKind::Zenith) {
        for (int k = 0; k < 3; ++k) {
            const float cycle = 4.6f + static_cast<float>(k) * 1.9f;
            const float phase = std::fmod(timeSec + static_cast<float>(k) * 2.3f, cycle);
            if (phase > 0.85f) continue;
            const float t = phase / 0.85f;
            const float fade = std::sin(t * kPi);
            const float sx0 = w * (0.18f + static_cast<float>(k) * 0.29f);
            const float sy0 = h * (0.06f + static_cast<float>(k) * 0.08f);
            const float headX = sx0 + t * 240.0f;
            const float headY = sy0 + t * 145.0f;
            const float tailX = headX - 78.0f;
            const float tailY = headY - 47.0f;
            NVGpaint st = nvgLinearGradient(
                vg, tailX, tailY, headX, headY,
                nvgRGBAf(gold.r, gold.g, gold.b, 0.0f),
                nvgRGBAf(1.0f, 0.96f, 0.86f, fade * (0.58f + beat * 0.25f) * (pal.isDaylight ? 0.55f : 1.0f)));
            nvgBeginPath(vg);
            nvgMoveTo(vg, tailX, tailY);
            nvgLineTo(vg, headX, headY);
            nvgStrokePaint(vg, st);
            nvgStrokeWidth(vg, 1.5f);
            nvgStroke(vg);
        }
    }
    nvgRestore(vg);
}

void drawLumiereViewfinder(
    NVGcontext* vg,
    float w,
    float h,
    LumiereRigKind rig,
    double curSec,
    const ThemePalette& pal) {
    nvgSave(vg);
    const float mX = 36.0f;
    const float mY = 74.0f;
    const float mB = 82.0f;
    const float arm = 18.0f;
    const NVGcolor brCol = pal.isDaylight
        ? nvgRGBA(15, 23, 42, 48)
        : nvgRGBA(255, 248, 232, 48);
    nvgStrokeColor(vg, brCol);
    nvgStrokeWidth(vg, 1.15f);

    nvgBeginPath(vg);
    nvgMoveTo(vg, mX, mY + arm); nvgLineTo(vg, mX, mY); nvgLineTo(vg, mX + arm, mY);
    nvgMoveTo(vg, w - mX - arm, mY); nvgLineTo(vg, w - mX, mY); nvgLineTo(vg, w - mX, mY + arm);
    nvgMoveTo(vg, mX, h - mB - arm); nvgLineTo(vg, mX, h - mB); nvgLineTo(vg, mX + arm, h - mB);
    nvgMoveTo(vg, w - mX - arm, h - mB); nvgLineTo(vg, w - mX, h - mB); nvgLineTo(vg, w - mX, h - mB - arm);
    nvgStroke(vg);

    setFontSafe(vg, "sans");
    nvgFontSize(vg, 11.5f);
    nvgFillColor(vg, pal.isDaylight ? nvgRGBA(15, 23, 42, 82) : nvgRGBA(255, 246, 224, 86));
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    nvgText(vg, mX + 8.0f, mY + 6.0f, lumiereRigCode(rig), nullptr);
    nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_TOP);
    nvgText(vg, w - mX - 8.0f, mY + 6.0f, fmtTime(curSec).c_str(), nullptr);
    nvgRestore(vg);
}

void drawCappellaVectorAvatar(
    NVGcontext* vg,
    float cx,
    float cy,
    float r,
    int personaIdx,
    bool isActive,
    float vocalBounce) {
    nvgSave(vg);
    const float sc = 1.0f + (isActive ? vocalBounce * 0.08f : 0.0f);
    nvgTranslate(vg, cx, cy - (isActive ? vocalBounce * 3.0f : 0.0f));
    nvgScale(vg, sc, sc);

    static constexpr float kBgR[4] = {0.96f, 0.36f, 0.32f, 0.64f};
    static constexpr float kBgG[4] = {0.56f, 0.72f, 0.80f, 0.54f};
    static constexpr float kBgB[4] = {0.58f, 0.96f, 0.66f, 0.94f};
    const int p = ((personaIdx % 4) + 4) % 4;

    nvgBeginPath(vg);
    nvgCircle(vg, 0.0f, 0.0f, r);
    nvgFillColor(vg, nvgRGBAf(kBgR[p], kBgG[p], kBgB[p], 0.94f));
    nvgFill(vg);

    const float headR = r * 0.56f;
    nvgBeginPath(vg);
    nvgCircle(vg, 0.0f, r * 0.08f, headR);
    nvgFillColor(vg, nvgRGBA(255, 248, 240, 250));
    nvgFill(vg);

    if (p == 0) {
        nvgBeginPath(vg);
        nvgMoveTo(vg, -headR * 0.82f, -headR * 0.32f);
        nvgLineTo(vg, -headR * 0.96f, -headR * 1.15f);
        nvgLineTo(vg, -headR * 0.22f, -headR * 0.72f);
        nvgClosePath(vg);
        nvgMoveTo(vg, headR * 0.82f, -headR * 0.32f);
        nvgLineTo(vg, headR * 0.96f, -headR * 1.15f);
        nvgLineTo(vg, headR * 0.22f, -headR * 0.72f);
        nvgClosePath(vg);
        nvgFillColor(vg, nvgRGBA(58, 36, 46, 235));
        nvgFill(vg);
    } else if (p == 1) {
        nvgBeginPath(vg);
        nvgArc(vg, 0.0f, r * 0.04f, headR * 1.16f, kPi, kTwoPi, NVG_CW);
        nvgStrokeColor(vg, nvgRGBA(24, 48, 86, 235));
        nvgStrokeWidth(vg, 2.6f);
        nvgStroke(vg);
        nvgBeginPath(vg);
        nvgRoundedRect(vg, -headR * 1.32f, -headR * 0.14f, headR * 0.36f, headR * 0.68f, 3.0f);
        nvgRoundedRect(vg, headR * 0.96f, -headR * 0.14f, headR * 0.36f, headR * 0.68f, 3.0f);
        nvgFillColor(vg, nvgRGBA(24, 48, 86, 235));
        nvgFill(vg);
    } else if (p == 2) {
        nvgSave(vg);
        nvgTranslate(vg, headR * 0.52f, -headR * 0.56f);
        traceFumeSpark(vg, headR * 0.85f);
        nvgFillColor(vg, nvgRGBA(255, 224, 96, 245));
        nvgFill(vg);
        nvgRestore(vg);
    } else {
        nvgStrokeColor(vg, nvgRGBA(52, 36, 78, 225));
        nvgStrokeWidth(vg, 1.5f);
        nvgBeginPath(vg);
        nvgCircle(vg, -headR * 0.38f, r * 0.06f, headR * 0.28f);
        nvgCircle(vg, headR * 0.38f, r * 0.06f, headR * 0.28f);
        nvgMoveTo(vg, -headR * 0.10f, r * 0.06f);
        nvgLineTo(vg, headR * 0.10f, r * 0.06f);
        nvgStroke(vg);
    }

    nvgFillColor(vg, nvgRGBA(32, 36, 52, 235));
    nvgBeginPath(vg);
    nvgCircle(vg, -headR * 0.36f, r * 0.06f, 1.9f);
    nvgCircle(vg, headR * 0.36f, r * 0.06f, 1.9f);
    nvgFill(vg);

    nvgBeginPath(vg);
    if (isActive && vocalBounce > 0.22f) {
        nvgCircle(vg, 0.0f, r * 0.34f, 2.4f + vocalBounce * 1.4f);
        nvgFillColor(vg, nvgRGBA(232, 96, 114, 235));
        nvgFill(vg);
    } else {
        nvgArc(vg, 0.0f, r * 0.26f, 3.2f, 0.22f, kPi - 0.22f, NVG_CW);
        nvgStrokeColor(vg, nvgRGBA(32, 36, 52, 220));
        nvgStrokeWidth(vg, 1.4f);
        nvgStroke(vg);
    }

    nvgRestore(vg);
}

void drawCappellaSticker(NVGcontext* vg, float x, float y, int kind, float scale, NVGcolor col) {
    nvgSave(vg);
    nvgTranslate(vg, x, y);
    nvgScale(vg, scale, scale);
    nvgBeginPath(vg);
    nvgCircle(vg, 0.0f, 0.0f, 13.0f);
    nvgFillColor(vg, nvgRGBA(255, 255, 255, 230));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBAf(col.r, col.g, col.b, 0.65f));
    nvgStrokeWidth(vg, 1.2f);
    nvgStroke(vg);

    if (kind == 0) {
        nvgFillColor(vg, col);
        nvgStrokeColor(vg, col);
        nvgStrokeWidth(vg, 1.8f);
        nvgBeginPath(vg);
        nvgCircle(vg, -2.5f, 3.8f, 3.0f);
        nvgFill(vg);
        nvgBeginPath(vg);
        nvgMoveTo(vg, 0.2f, 3.5f);
        nvgLineTo(vg, 0.2f, -5.5f);
        nvgLineTo(vg, 5.2f, -3.5f);
        nvgStroke(vg);
    } else if (kind == 1) {
        traceFumeSpark(vg, 12.0f);
        nvgFillColor(vg, col);
        nvgFill(vg);
    } else {
        nvgBeginPath(vg);
        nvgMoveTo(vg, 0.0f, 5.5f);
        nvgBezierTo(vg, -8.0f, 0.5f, -7.5f, -6.5f, 0.0f, -2.0f);
        nvgBezierTo(vg, 7.5f, -6.5f, 8.0f, 0.5f, 0.0f, 5.5f);
        nvgClosePath(vg);
        nvgFillColor(vg, nvgRGBA(236, 72, 118, 240));
        nvgFill(vg);
    }
    nvgRestore(vg);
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
    fumeCamPrimed_ = false;
    claddaghPrimed_ = false;
    monetIntroTimer_ = 0.0f;
    hanabiLastPara_ = -1;
    hanabiTransTimer_ = 1.0f;
    metaphorLastCutLine_ = -1;
    sonnetGlitchAmt_ = 0.0f;
    sonnetIconPop_ = 0.0f;
    temperaInkAge_ = -1.0f;
    nebbiaBreathAge_ = -1.0f;
}

void LyricStageRenderer::drawStageByStyle(
    NVGcontext* vg,
    VisualizerStyle style,
    float w,
    float h,
    float dtSec,
    float timeSec,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    const AudioBands& bands,
    const std::optional<Track>& track,
    FoliaAppController& app,
    unsigned int trackSeed,
    bool hideClassicCover,
    unsigned int bgTexId) {
    // Layer BackgroundStyle overlays when complementary to the active visualizer
    const bool styleHasOwnGeo = (style == VisualizerStyle::Partita ||
                                 style == VisualizerStyle::Cadenza ||
                                 style == VisualizerStyle::Tilt ||
                                 style == VisualizerStyle::Cappella);
    const bool styleOwnsBackdrop = (style == VisualizerStyle::Pendolo ||
                                    style == VisualizerStyle::Lumiere ||
                                    style == VisualizerStyle::Hanabi ||
                                    style == VisualizerStyle::Metaphor ||
                                    style == VisualizerStyle::Monet ||
                                    style == VisualizerStyle::Still ||
                                    style == VisualizerStyle::Tempera ||
                                    style == VisualizerStyle::Diorama ||
                                    style == VisualizerStyle::Nebbia ||
                                    style == VisualizerStyle::Machi);
    if (app.backgroundStyle() == BackgroundStyle::Sora && !styleOwnsBackdrop) {
        drawStarfieldLayer(vg, w, h, timeSec, pal, 0.0f);
    } else if (app.backgroundStyle() == BackgroundStyle::Latent &&
               !styleHasOwnGeo &&
               style != VisualizerStyle::Fume &&
               !styleOwnsBackdrop) {
        drawGeometricLayer(vg, w, h, timeSec, pal, trackSeed, true);
    }

    switch (style) {
        case VisualizerStyle::Classic:
            drawClassic(vg, w, h, doc, q, pal, bands, app.coverTextureHandle(), track, hideClassicCover);
            break;
        case VisualizerStyle::Fume:
            drawFume(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Lumiere:
            drawLumiere(vg, w, h, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Partita:
            drawGeometricLayer(vg, w, h, timeSec, pal, trackSeed, true);
            drawPartita(vg, w, h, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Cadenza:
            drawGeometricLayer(vg, w, h, timeSec, pal, trackSeed, true);
            drawCadenza(vg, w, h, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Pendolo:
            drawPendolo(vg, w, h, doc, q, curSec, pal, timeSec, app.coverTextureHandle(), track);
            break;
        case VisualizerStyle::Tilt:
            drawGeometricLayer(vg, w, h, timeSec, pal, trackSeed, true);
            drawTilt(vg, w, h, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Cappella:
            drawGeometricLayer(vg, w, h, timeSec, pal, trackSeed, true);
            drawCappella(vg, w, h, doc, q, curSec, pal, timeSec, app.coverTextureHandle(), track, app);
            break;
        case VisualizerStyle::Hanabi:
            drawHanabi(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Metaphor:
            drawMetaphor(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Claddagh:
            drawCladdagh(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Monet:
            drawMonet(vg, w, h, dtSec, doc, q, curSec, pal, bands, timeSec, app.coverTextureHandle(), track);
            break;
        case VisualizerStyle::Still:
            drawStill(vg, w, h, doc, q, pal, track);
            break;
        case VisualizerStyle::Sonnet:
            drawSonnet(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track, bgTexId);
            break;
        case VisualizerStyle::Tempera:
            drawTempera(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Diorama:
            drawDiorama(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Nebbia:
            drawNebbia(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Machi:
            drawMachi(vg, w, h, dtSec, doc, q, curSec, pal, timeSec, track);
            break;
        case VisualizerStyle::Count:
            break;
    }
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
    bool hideClassicCover,
    unsigned int bgTexId) {
    const float p = std::clamp(transitionMix, 0.0f, 1.0f);
    if (p <= 0.002f) return;

    const auto pal = app.blendedPalette();
    const auto bands = app.playbackBands();
    const auto track = app.currentTrack();
    const auto doc = app.currentLyricsSnapshot();
    const double curSec = app.playbackPositionSec();
    const auto q = LyricParser::queryAt(doc, curSec, app.lyricOffsetMs());
    const float dt = std::clamp(dtSec, 0.001f, 0.05f);

    // Compile whole-song choreography program whenever track or lyrics change
    const std::string trackKey = track
        ? (std::string(sourceIdKey(track->source)) + ":" + track->id + ":" + track->title)
        : std::string("none");
    if (!songProgram_.valid || trackKey != compiledTrackKey_ || doc.lines.size() != compiledLineCount_) {
        const bool isRealTrackSwitch = songProgram_.valid && (trackKey != compiledTrackKey_);
        songProgram_ = compileSongProgram(trackKey, doc, track ? track->durationSec : 0.0);
        compiledTrackKey_ = trackKey;
        compiledLineCount_ = doc.lines.size();
        fumeCamPrimed_ = false;
        claddaghPrimed_ = false;
        hanabiLastPara_ = -1;
        metaphorLastCutLine_ = -1;
        if (isRealTrackSwitch) {
            trackHandoffTrans_ = 0.0f;
            monetIntroTimer_ = 0.0f;
            metaphorInvert_ = 0.0f;
            metaphorFlood_ = 0.42f;
            sonnetGlitchAmt_ = 0.0f;
            sonnetIconPop_ = 0.0f;
            temperaInkAge_ = -1.0f;
            nebbiaBreathAge_ = -1.0f;
            dioramaRippleAge_.fill(-1.0f);
        }
    }
    if (trackHandoffTrans_ < 1.0f) {
        trackHandoffTrans_ = std::min(1.0f, trackHandoffTrans_ + dt / 0.42f);
    }

    // Smooth audio band springs (Folia stiffness=300, damping=30 feel) + real-time drum/beat sync
    const float bandLerp = 1.0f - std::exp(-dt * 14.0f);
    smoothBass_ += (bands.bass - smoothBass_) * bandLerp;
    smoothMid_ += (bands.mid - smoothMid_) * bandLerp;
    smoothTreble_ += (bands.treble - smoothTreble_) * bandLerp;
    smoothPower_ += (bands.peakPower - smoothPower_) * bandLerp;

    const float fastRise = 1.0f - std::exp(-dt * 28.0f);
    const float drumFall = 1.0f - std::exp(-dt * 10.5f);
    smoothKick_ += (bands.kickEnergy - smoothKick_) * (bands.kickEnergy > smoothKick_ ? fastRise : drumFall);
    smoothSnare_ += (bands.snareEnergy - smoothSnare_) * (bands.snareEnergy > smoothSnare_ ? fastRise : drumFall);
    smoothHihat_ += (bands.hihatEnergy - smoothHihat_) * (bands.hihatEnergy > smoothHihat_ ? fastRise : drumFall);
    smoothBeat_ += (bands.beatImpact - smoothBeat_) * (bands.beatImpact > smoothBeat_ ? fastRise : drumFall);
    smoothDownbeat_ += (bands.downbeatImpact - smoothDownbeat_) * (bands.downbeatImpact > smoothDownbeat_ ? fastRise : drumFall);

    // Prime scroll spring on stage entry so lyrics glide gently into focus instead of jumping across rows
    if (pendingLinePrime_) {
        pendingLinePrime_ = false;
        const float targetIdx = (q.activeIndex >= 0) ? static_cast<float>(q.activeIndex) : 0.0f;
        if (std::abs(smoothLinePos_ - targetIdx) > 3.0f) {
            smoothLinePos_ = std::max(0.0f, targetIdx - 0.55f);
            smoothLineVel_ = 0.0f;
        }
    }

    // Track line entrance timer for crisp spring reveals & Pendolo mechanical detent kick
    bool lineChanged = false;
    if (q.activeIndex != lastActiveLine_) {
        lastActiveLine_ = q.activeIndex;
        lineEnterTimer_ = 0.0f;
        lineChanged = true;
    } else {
        lineEnterTimer_ += dt;
    }

    // Critically damped spring toward active lyric line
    const float targetPos = (q.activeIndex >= 0) ? static_cast<float>(q.activeIndex) : 0.0f;
    const float acc = (targetPos - smoothLinePos_) * 78.0f - smoothLineVel_ * 16.5f;
    smoothLineVel_ += acc * dt;
    smoothLinePos_ += smoothLineVel_ * dt;

    // Detect fresh beat / kick / snare impulse edges for Pendolo drumhead & mechanical detent
    const bool newBeatEdge = (bands.beatCount != lastBeatCount_ && bands.beatCount != 0);
    if (newBeatEdge) {
        lastBeatCount_ = bands.beatCount;
    }

    // Pendolo horological motion + under-damped detent + real drumhead physics
    if (!app.isPlaybackPaused()) {
        pendoloEscapement_ += dt * (0.14f + smoothBass_ * 0.11f + smoothKick_ * 0.08f);
        const int curIntSec = static_cast<int>(std::floor(std::max(0.0, curSec)));
        if (curIntSec != pendoloLastSec_) {
            pendoloLastSec_ = curIntSec;
            pendoloDetentVel_ += 0.35f; // subtle 1Hz watch tick impulse
        }
        const float targetSecAngle = static_cast<float>(curIntSec) * (kTwoPi / 15.0f);
        pendoloSecondAngle_ += (targetSecAngle - pendoloSecondAngle_) * (1.0f - std::exp(-dt * 12.0f));
    }

    if (lineChanged) {
        pendoloDetentVel_ += 1.45f; // crisp mechanical escapement snap on line advance
    }
    if (newBeatEdge && bands.kickEnergy > 0.28f) {
        const float imp = std::clamp(bands.kickEnergy, 0.25f, 1.0f);
        pendoloDrumBulgeVel_ += 0.65f * imp;
        pendoloShockAge_ = 0.0f;
        const float ang = static_cast<float>(bands.beatCount) * 2.39996f;
        pendoloShakeX_ += std::cos(ang) * 3.8f * imp;
        pendoloShakeY_ += std::sin(ang) * 3.2f * imp;
    }
    if (bands.snareEnergy > 0.36f && smoothSnare_ < bands.snareEnergy) {
        const float dir = (bands.beatCount & 1u) ? 1.0f : -1.0f;
        pendoloSnareTiltVel_ += dir * 0.34f * bands.snareEnergy;
    }

    // Sub-stepped under-damped mechanical springs (detent, drumhead radial bulge, snare tilt)
    {
        const float detentAcc = -165.0f * pendoloDetentAngle_ - 11.5f * pendoloDetentVel_;
        pendoloDetentVel_ += detentAcc * dt;
        pendoloDetentAngle_ = std::clamp(pendoloDetentAngle_ + pendoloDetentVel_ * dt, -0.14f, 0.14f);

        const float bulgeTarget = smoothKick_ * 0.036f + smoothDownbeat_ * 0.018f;
        const float bulgeAcc = 240.0f * (bulgeTarget - pendoloDrumBulge_) - 15.0f * pendoloDrumBulgeVel_;
        pendoloDrumBulgeVel_ += bulgeAcc * dt;
        pendoloDrumBulge_ = std::clamp(pendoloDrumBulge_ + pendoloDrumBulgeVel_ * dt, -0.02f, 0.065f);

        const float tiltAcc = -210.0f * pendoloSnareTilt_ - 14.0f * pendoloSnareTiltVel_;
        pendoloSnareTiltVel_ += tiltAcc * dt;
        pendoloSnareTilt_ = std::clamp(pendoloSnareTilt_ + pendoloSnareTiltVel_ * dt, -0.06f, 0.06f);

        const float shakeDecay = std::exp(-dt * 18.0f);
        pendoloShakeX_ *= shakeDecay;
        pendoloShakeY_ *= shakeDecay;
        if (pendoloShockAge_ >= 0.0f) {
            pendoloShockAge_ += dt;
            if (pendoloShockAge_ > 0.65f) pendoloShockAge_ = -1.0f;
        }
    }

    // Track smooth softFocus style-switch crossfade
    const VisualizerStyle style = app.visualizerStyle();
    if (!styleInit_) {
        currentStyle_ = style;
        prevStyle_ = style;
        styleTrans_ = 1.0f;
        styleInit_ = true;
    } else if (style != currentStyle_) {
        prevStyle_ = currentStyle_;
        currentStyle_ = style;
        styleTrans_ = 0.0f;
        if (style == VisualizerStyle::Monet) monetIntroTimer_ = 0.0f;
        if (style == VisualizerStyle::Claddagh) claddaghPrimed_ = false;
    }
    if (styleTrans_ < 1.0f) {
        styleTrans_ = std::min(1.0f, styleTrans_ + dt / 0.36f);
    }

    // Phase 2 runtime motion updates (Hanabi / Metaphor / Claddagh / Monet)
    {
        const auto* curParaSpan = (q.activeIndex >= 0) ? songProgram_.spanForLine(q.activeIndex) : nullptr;
        const int curParaIdx = (q.activeIndex >= 0) ? songProgram_.paragraphForLine(q.activeIndex) : -1;
        const bool isChorusNow = curParaSpan ? curParaSpan->isChorus : false;

        // (a) Hanabi: rising world drift, paragraph whip/ascend/flash/bloom transitions, beat bursts, chorus bloom weight
        if (!app.isPlaybackPaused()) {
            hanabiWorldY_ += dt * (46.0f + smoothBass_ * 26.0f + smoothBeat_ * 22.0f);
            if (hanabiWorldY_ > 100000.0f) hanabiWorldY_ -= 100000.0f;
        }
        if (curParaIdx >= 0 && curParaIdx != hanabiLastPara_) {
            if (hanabiLastPara_ >= 0) {
                const std::uint32_t roll = hashMix32(songProgram_.songSeed ^ static_cast<std::uint32_t>(curParaIdx * 1315423911u));
                int nextKind = 0; // ascend (50% frequency matching chooseHanabiTransition)
                if (hanabiTransKind_ == 0 || (roll & 1u) != 0u) {
                    nextKind = (hanabiTransKind_ == 1) ? 2 : ((roll & 2u) ? 1 : 2);
                }
                hanabiTransKind_ = nextKind;
                hanabiTransTimer_ = 0.0f;
                hanabiRotVel_ += ((curParaIdx & 1) ? 1.0f : -1.0f) * 0.95f;
            }
            hanabiLastPara_ = curParaIdx;
        }
        if (hanabiTransTimer_ < 1.0f) {
            const float transDur = (hanabiTransKind_ == 1) ? 0.38f : 0.72f;
            hanabiTransTimer_ = std::min(1.0f, hanabiTransTimer_ + dt / transDur);
        }
        {
            const float rotAcc = -62.0f * hanabiRot_ - 11.5f * hanabiRotVel_;
            hanabiRotVel_ += rotAcc * dt;
            hanabiRot_ = std::clamp(hanabiRot_ + hanabiRotVel_ * dt, -0.35f, 0.35f);
        }
        hanabiChorusWeight_ += ((isChorusNow ? 1.0f : 0.0f) - hanabiChorusWeight_) * (1.0f - std::exp(-dt * 4.5f));
        for (int i = 0; i < 6; ++i) {
            float& age = hanabiBeatBurstAge_[static_cast<std::size_t>(i)];
            if (age >= 0.0f) {
                age += dt;
                if (age > 1.9f) age = -1.0f;
            }
        }
        if (newBeatEdge && (bands.kickEnergy > 0.36f || bands.downbeatImpact > 0.42f)) {
            const std::size_t slot = static_cast<std::size_t>(hanabiBurstCursor_ % 6);
            hanabiBurstCursor_ = (hanabiBurstCursor_ + 1) % 6;
            const std::uint32_t h = hashMix32(songProgram_.songSeed ^ (bands.beatCount * 2654435761u));
            hanabiBeatBurstAge_[slot] = 0.0f;
            hanabiBeatBurstX_[slot] = 0.14f + hashUnitFloat(h, 1) * 0.72f;
            hanabiBeatBurstY_[slot] = 0.14f + hashUnitFloat(h, 2) * 0.34f;
        }

        // (b) Metaphor: ink/paper chorus inversion, dramatic cut ink flood, subtle lens cut zoom/tilt
        const float targetInvert = (isChorusNow && ((curParaIdx & 1) == 0)) ? 1.0f : 0.0f;
        metaphorInvert_ += (targetInvert - metaphorInvert_) * (1.0f - std::exp(-dt * 4.2f));
        if (q.activeIndex >= 0 && q.activeIndex != metaphorLastCutLine_) {
            const bool paraJump = (metaphorLastCutLine_ >= 0) &&
                (songProgram_.paragraphForLine(q.activeIndex) != songProgram_.paragraphForLine(metaphorLastCutLine_));
            metaphorLastCutLine_ = q.activeIndex;
            metaphorFlood_ = std::max(metaphorFlood_, paraJump ? 0.58f : 0.24f);
            const std::uint32_t mh = hashMix32(songProgram_.songSeed ^ static_cast<std::uint32_t>(q.activeIndex * 2246822519u));
            metaphorCamZoom_ = 1.022f + hashUnitFloat(mh, 3) * 0.028f;
            metaphorCamRot_ = (hashUnitFloat(mh, 4) - 0.5f) * 0.036f;
        }
        metaphorFlood_ *= std::exp(-dt * 4.8f);
        metaphorCamZoom_ += (1.0f - metaphorCamZoom_) * (1.0f - std::exp(-dt * 3.8f));
        metaphorCamRot_ += (0.0f - metaphorCamRot_) * (1.0f - std::exp(-dt * 3.2f));

        // (c) Claddagh: 180-degree ring offset spring (tracks targetPos * PI)
        const float targetRingAngle = targetPos * kPi;
        if (!claddaghPrimed_ || std::abs(targetRingAngle - claddaghLineOff_) > kPi * 3.2f) {
            claddaghLineOff_ = targetRingAngle;
            claddaghLineVel_ = 0.0f;
            claddaghPrimed_ = true;
        } else {
            const float cAcc = (targetRingAngle - claddaghLineOff_) * 54.0f - claddaghLineVel_ * 14.5f;
            claddaghLineVel_ += cAcc * dt;
            claddaghLineOff_ += claddaghLineVel_ * dt;
        }

        // (d) Monet: smooth staggered poster intro timer
        if (monetIntroTimer_ < 10.0f) {
            monetIntroTimer_ = std::min(10.0f, monetIntroTimer_ + dt);
        }

        // Phase 3 runtime motion updates (Sonnet / Tempera / Diorama / Nebbia / Machi)
        // (e) Sonnet: beat-punch camera zoom, alternating tilt, treble line lift, glitch tear & icon pop
        {
            const float targetZoom = 1.0f + smoothBeat_ * 0.06f + smoothDownbeat_ * 0.05f;
            sonnetBeatZoom_ += (targetZoom - sonnetBeatZoom_) * (1.0f - std::exp(-dt * 18.0f));
            const float rotDir = ((bands.beatCount & 1u) != 0u) ? 1.0f : -1.0f;
            const float targetRot = rotDir * (0.0105f * smoothBeat_ + 0.008f * smoothDownbeat_);
            sonnetBeatRot_ += (targetRot - sonnetBeatRot_) * (1.0f - std::exp(-dt * 14.0f));
            sonnetTrebleLift_ += (std::clamp(smoothTreble_ * 1.15f + smoothHihat_ * 0.45f, 0.0f, 1.0f) - sonnetTrebleLift_)
                * (1.0f - std::exp(-dt * 12.0f));
            if (lineChanged) {
                sonnetGlitchAmt_ = std::max(sonnetGlitchAmt_, 0.56f);
                sonnetIconPop_ = 1.0f;
            }
            if (newBeatEdge && bands.downbeatImpact > 0.42f) {
                sonnetGlitchAmt_ = std::max(sonnetGlitchAmt_, 0.48f + bands.downbeatImpact * 0.34f);
                sonnetIconPop_ = std::max(sonnetIconPop_, 0.72f);
            }
            sonnetGlitchAmt_ *= std::exp(-dt * 8.5f);
            if (sonnetGlitchAmt_ < 0.005f) sonnetGlitchAmt_ = 0.0f;
            sonnetIconPop_ *= std::exp(-dt * 7.2f);
            if (sonnetIconPop_ < 0.005f) sonnetIconPop_ = 0.0f;
        }

        // (f) Tempera: beat-triggered ink/gouache splash expanding envelope
        if (temperaInkAge_ >= 0.0f) {
            temperaInkAge_ += dt;
            if (temperaInkAge_ > 0.50f) temperaInkAge_ = -1.0f;
        }
        if (newBeatEdge && (bands.kickEnergy > 0.34f || bands.snareEnergy > 0.38f || bands.downbeatImpact > 0.40f)) {
            const std::uint32_t th = hashMix32(songProgram_.songSeed ^ (bands.beatCount * 2246822519u));
            temperaInkAge_ = 0.0f;
            temperaInkX_ = 0.16f + hashUnitFloat(th, 1) * 0.68f;
            temperaInkY_ = 0.18f + hashUnitFloat(th, 2) * 0.62f;
            temperaInkStrength_ = std::clamp(0.48f + bands.kickEnergy * 0.35f + bands.downbeatImpact * 0.30f, 0.45f, 1.0f);
        }

        // (g) Diorama: 3D water-mirror concentric beat ripple ring buffer (6 slots, 2.2s lifespan)
        for (int i = 0; i < 6; ++i) {
            float& age = dioramaRippleAge_[static_cast<std::size_t>(i)];
            if (age >= 0.0f) {
                age += dt;
                if (age > 2.22f) age = -1.0f;
            }
        }
        if (newBeatEdge && (bands.kickEnergy > 0.28f || bands.downbeatImpact > 0.35f)) {
            const std::size_t slot = static_cast<std::size_t>(dioramaRippleCursor_ % 6);
            dioramaRippleCursor_ = (dioramaRippleCursor_ + 1) % 6;
            const std::uint32_t dh = hashMix32(songProgram_.songSeed ^ (bands.beatCount * 1664525u + 1013904223u));
            dioramaRippleAge_[slot] = 0.0f;
            dioramaRippleX_[slot] = 0.18f + hashUnitFloat(dh, 1) * 0.64f;
            dioramaRippleZ_[slot] = 0.18f + hashUnitFloat(dh, 2) * 0.66f;
            dioramaRippleStr_[slot] = std::clamp(0.55f + bands.kickEnergy * 0.35f + bands.downbeatImpact * 0.40f, 0.50f, 1.25f);
        }

        // (h) Nebbia: finger-wipe spotlight cursor gliding smoothly across active lyric line + breath bloom
        {
            float targetCx = 0.50f;
            float targetCy = 0.48f;
            if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
                const auto& al = doc.lines[static_cast<std::size_t>(q.activeIndex)];
                const double lineEnd = resolveLineEndSec(doc, q.activeIndex);
                const float lp = static_cast<float>(std::clamp((curSec - al.startSec) / std::max(0.35, lineEnd - al.startSec), 0.0, 1.0));
                targetCx = 0.18f + 0.64f * lp;
                targetCy = 0.47f + std::sin(lp * kPi) * 0.04f;
            } else {
                targetCx = 0.50f + std::sin(timeSec * 0.35f) * 0.22f;
                targetCy = 0.48f + std::cos(timeSec * 0.28f) * 0.06f;
            }
            const float curLerp = 1.0f - std::exp(-dt * 5.2f);
            nebbiaCursorX_ += (targetCx - nebbiaCursorX_) * curLerp;
            nebbiaCursorY_ += (targetCy - nebbiaCursorY_) * curLerp;
            if (lineChanged) {
                nebbiaBreathAge_ = 0.0f;
            } else if (nebbiaBreathAge_ >= 0.0f) {
                nebbiaBreathAge_ += dt;
                if (nebbiaBreathAge_ > 1.40f) nebbiaBreathAge_ = -1.0f;
            }
        }

        // (i) Machi: continuous street pan scroll + warm neon/streetlamp beat pulse
        if (!app.isPlaybackPaused()) {
            machiScroll_ += dt;
            if (machiScroll_ > 10000.0f) machiScroll_ -= 10000.0f;
        }
        const float targetLamp = std::clamp(smoothBeat_ * 0.75f + smoothBass_ * 0.45f, 0.0f, 1.0f);
        machiLampPulse_ += (targetLamp - machiLampPulse_) * (1.0f - std::exp(-dt * 11.0f));
    }

    // Step GlowWord kinetic spring pool when Partita/Cadenza is visible
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size()) &&
        (currentStyle_ == VisualizerStyle::Partita || currentStyle_ == VisualizerStyle::Cadenza ||
         (styleTrans_ < 1.0f && (prevStyle_ == VisualizerStyle::Partita || prevStyle_ == VisualizerStyle::Cadenza)))) {
        const auto units = buildCjkSemanticUnits(doc.lines[static_cast<std::size_t>(q.activeIndex)], 8);
        if (wordPool_.activeLineIndex() != q.activeIndex || wordPool_.count() != static_cast<int>(units.size())) {
            wordPool_.resetForLine(
                q.activeIndex,
                static_cast<int>(units.size()),
                songProgram_.songSeed ^ static_cast<std::uint32_t>(q.activeIndex * 2654435761u));
        }
        const auto* para = songProgram_.spanForLine(q.activeIndex);
        wordPool_.step(dt, curSec, units, para ? para->isChorus : false, smoothBeat_);
    }

    const unsigned int trackSeed = track ? hashString(track->id + track->title) : 0xF011Au;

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

        if (styleTrans_ < 0.995f && prevStyle_ != currentStyle_) {
            // Upstream softFocus style-switch crossfade
            const float easeT = smoothstep01(0.0f, 1.0f, styleTrans_);
            const float outAlpha = (1.0f - easeT) * bodyAlpha;
            const float inAlpha = easeT * bodyAlpha;

            if (outAlpha > 0.01f) {
                const float outScale = 1.0f + easeT * 0.045f;
                nvgSave(vg);
                stageLayerAlpha_ = outAlpha;
                nvgGlobalAlpha(vg, outAlpha);
                nvgTranslate(vg, width * 0.5f, height * 0.5f);
                nvgScale(vg, outScale, outScale);
                nvgTranslate(vg, -width * 0.5f, -height * 0.5f);
                drawStageByStyle(vg, prevStyle_, width, height, dt, timeSec, doc, q, curSec, pal, bands, track, app, trackSeed, hideClassicCover, bgTexId);
                nvgRestore(vg);
            }
            if (inAlpha > 0.01f) {
                const float inScale = 0.955f + easeT * 0.045f;
                nvgSave(vg);
                stageLayerAlpha_ = inAlpha;
                nvgGlobalAlpha(vg, inAlpha);
                nvgTranslate(vg, width * 0.5f, height * 0.5f);
                nvgScale(vg, inScale, inScale);
                nvgTranslate(vg, -width * 0.5f, -height * 0.5f);
                drawStageByStyle(vg, currentStyle_, width, height, dt, timeSec, doc, q, curSec, pal, bands, track, app, trackSeed, hideClassicCover, bgTexId);
                nvgRestore(vg);
            }

            // Real GPU softFocus Kawase blur bridge (upstream styleTransition/softFocus.ts)
            const float midArc = std::sin(easeT * kPi);
            if (bgTexId != 0 && midArc > 0.04f) {
                glFx_.renderSoftFocusBlurPass(
                    vg, 0.0f, 0.0f, width, height, bgTexId,
                    8.0f * midArc, 1.0f + 0.022f * midArc,
                    midArc * (pal.isDaylight ? 0.34f : 0.38f) * bodyAlpha);
            }
            const float veil = midArc * (pal.isDaylight ? 0.12f : 0.08f) * bodyAlpha;
            if (veil > 0.005f) {
                nvgBeginPath(vg);
                nvgRect(vg, 0.0f, 0.0f, width, height);
                nvgFillColor(vg, pal.isDaylight
                    ? nvgRGBAf(0.98f, 0.98f, 1.0f, veil)
                    : nvgRGBAf(pal.orbHighlight.r * 0.4f + 0.5f, pal.orbHighlight.g * 0.4f + 0.5f, pal.orbHighlight.b * 0.4f + 0.6f, veil));
                nvgFill(vg);
            }
        } else {
            drawStageByStyle(vg, currentStyle_, width, height, dt, timeSec, doc, q, curSec, pal, bands, track, app, trackSeed, hideClassicCover, bgTexId);
        }

        // SongProgram compiled closing Outro Credit Card during end-of-song tail (non-Classic/non-Still)
        if (track && songProgram_.isOutroCardActive(curSec) &&
            currentStyle_ != VisualizerStyle::Classic &&
            currentStyle_ != VisualizerStyle::Still &&
            currentStyle_ != VisualizerStyle::Monet) {
            const double span = std::max(0.5, songProgram_.outroCard.endSec - songProgram_.outroCard.startSec);
            const float u = static_cast<float>(std::clamp((curSec - songProgram_.outroCard.startSec) / span, 0.0, 1.0));
            const float cardA = smoothstep01(0.0f, 0.18f, u) * (1.0f - smoothstep01(0.82f, 1.0f, u)) * bodyAlpha;
            if (cardA > 0.02f) {
                const auto ui = makeUiTokens(pal);
                const float cardW = 420.0f;
                const float cardH = 112.0f;
                const float cx = width * 0.5f;
                const float cy = height * 0.52f;
                nvgSave(vg);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, cx - cardW * 0.5f, cy - cardH * 0.5f, cardW, cardH, 20.0f);
                nvgFillColor(vg, scaleAlpha(ui.pillBg, 0.78f * cardA));
                nvgFill(vg);
                nvgStrokeColor(vg, withAlpha(ui.accent, 0.42f * cardA));
                nvgStrokeWidth(vg, 1.1f);
                nvgStroke(vg);

                drawFoliaIcon(vg, FoliaIcon::Sparkles, cx, cy - 30.0f, 9.0f, withAlpha(ui.accent, 0.92f * cardA), 1.5f);
                setFontSafe(vg, "serif");
                nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                nvgFontSize(vg, 22.0f);
                nvgFillColor(vg, withAlpha(ui.textPrimary, 0.96f * cardA));
                nvgText(vg, cx, cy + 2.0f, truncateUtf8(track->title, 26).c_str(), nullptr);

                setFontSafe(vg, "sans");
                nvgFontSize(vg, 13.5f);
                nvgFillColor(vg, withAlpha(ui.textSecondary, 0.86f * cardA));
                const std::string sub = track->artist + (track->album.empty() ? "" : ("  ·  " + track->album));
                nvgText(vg, cx, cy + 31.0f, truncateUtf8(sub, 36).c_str(), nullptr);
                nvgRestore(vg);
            }
        }

        // Subtle GPU softFocus cross-track handoff blur so track switches dissolve smoothly
        if (trackHandoffTrans_ < 0.995f) {
            const float ht = smoothstep01(0.0f, 1.0f, trackHandoffTrans_);
            const float midArc = std::sin(ht * kPi);
            if (bgTexId != 0 && midArc > 0.04f) {
                glFx_.renderSoftFocusBlurPass(
                    vg, 0.0f, 0.0f, width, height, bgTexId,
                    9.0f * midArc, 1.0f + 0.020f * midArc,
                    midArc * 0.36f * bodyAlpha);
            }
            const float hVeil = midArc * (pal.isDaylight ? 0.14f : 0.10f) * bodyAlpha;
            if (hVeil > 0.004f) {
                nvgBeginPath(vg);
                nvgRect(vg, 0.0f, 0.0f, width, height);
                nvgFillColor(vg, pal.isDaylight
                    ? nvgRGBAf(0.98f, 0.98f, 1.0f, hVeil)
                    : nvgRGBAf(pal.backdrop.r * 0.5f + 0.12f, pal.backdrop.g * 0.5f + 0.12f, pal.backdrop.b * 0.5f + 0.18f, hVeil));
                nvgFill(vg);
            }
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

            NVGpaint sSh = nvgBoxGradient(vg, width - 272.0f, 27.0f, 244.0f, 38.0f, 19.0f, 14.0f,
                                          nvgRGBA(15, 23, 42, static_cast<int>(26 * effChrome)), nvgRGBA(15, 23, 42, 0));
            nvgBeginPath(vg);
            nvgRect(vg, width - 286.0f, 14.0f, 272.0f, 64.0f);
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

        // Style pill top-right (tap or L/R cycles all 13 Folia styles!)
        const std::string styleText = std::string(visualizerStyleName(style)) + "  [L/R]";
        nvgBeginPath(vg);
        nvgRoundedRect(vg, width - 272.0f, 24.0f, 244.0f, 38.0f, 19.0f);
        nvgFillColor(vg, scaleAlpha(ui.pillBg, effChrome));
        nvgFill(vg);
        nvgStrokeColor(vg, withAlpha(ui.accent, 0.45f * effChrome));
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);

        nvgFontSize(vg, 14.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, withAlpha(ui.accent, 0.96f * effChrome));
        nvgText(vg, width - 150.0f, 43.0f, styleText.c_str(), nullptr);
        nvgRestore(vg);
    }

    // Live network / cache telemetry pill in Stage top-right (visible even when HUD fades on stall/error!)
    {
        const BgNetState ns = app.playbackNetState();
        const std::uint8_t bufPct = app.playbackBufferPercent();
        const std::uint16_t spd = app.playbackNetSpeedKBps();
        const std::uint8_t retry = app.playbackRetryCount();
        const auto curStreamSnap = app.currentStreamSnapshot();
        const bool isTrialAuthExpired = curStreamSnap.isTrial && track &&
            ((track->source == SourceId::QQ && app.qqAccount().authExpired) ||
             (track->source == SourceId::Netease && app.neteaseAccount().authExpired) ||
             (app.statusBannerSnapshot().find("过期") != std::string::npos));
        const bool urgent = (ns == BgNetState::ResolvingUrl || ns == BgNetState::Connecting ||
                             ns == BgNetState::Buffering || ns == BgNetState::Reconnecting ||
                             ns == BgNetState::RefreshingUrl || ns == BgNetState::NetError ||
                             ns == BgNetState::StreamError ||
                             isTrialAuthExpired);
        const float pillAlpha = urgent ? std::max(effChrome, 0.88f * chromeMix) : effChrome;

        if (track && pillAlpha > 0.04f) {
            const auto ui = makeUiTokens(pal);
            std::string netTxt;
            NVGcolor dotCol = ui.accent;
            if (isTrialAuthExpired) {
                netTxt = "授权已过期 · 仅试听（请重新扫码）";
                dotCol = nvgRGB(239, 68, 68);
            } else if (curStreamSnap.isTrial &&
                       (ns == BgNetState::Streaming || ns == BgNetState::CachedLocal || ns == BgNetState::Idle)) {
                netTxt = "VIP 试听片段";
                dotCol = nvgRGB(245, 180, 66);
            } else if (ns == BgNetState::CachedLocal) {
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
                if (retry > 0) std::snprintf(b, sizeof(b), "正在重连续播 (%u/4)", std::min<unsigned>(retry, 4u));
                else std::snprintf(b, sizeof(b), "正在重连续播...");
                netTxt = b;
                dotCol = nvgRGB(251, 146, 60);
            } else if (ns == BgNetState::RefreshingUrl) {
                netTxt = "直链已过期 · 刷新续播中";
                dotCol = nvgRGB(251, 146, 60);
            } else if (ns == BgNetState::NetError) {
                netTxt = "网络异常 · 按 A 重试";
                dotCol = nvgRGB(239, 68, 68);
            } else if (ns == BgNetState::StreamError) {
                // Non-network failure: show the real cause (format/VIP/auth) instead of "网络异常"
                std::string cause = app.statusBannerSnapshot();
                if (cause.empty()) cause = "音源/格式异常";
                if (cause.size() > 96) {
                    cause.resize(96);
                    while (!cause.empty() && (static_cast<unsigned char>(cause.back()) & 0xC0) == 0x80) cause.pop_back();
                }
                netTxt = cause + " · 按 A 重试";
                dotCol = nvgRGB(239, 68, 68);
            } else if (ns == BgNetState::Streaming) {
                if (spd > 0 || (app.cacheLimitMb() > 0 && bufPct < 100)) {
                    char b[64];
                    if (spd > 0) std::snprintf(b, sizeof(b), "全速缓存 %u%% · %u KB/s", bufPct, spd);
                    else std::snprintf(b, sizeof(b), "全速缓存 %u%%", bufPct);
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
                const float pillX = width - 284.0f - pillW;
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
// 2. Fume (浮名) — Full-Song 2D Editorial Magazine World + Spring Camera + Golden Stamp + Bloom
// ============================================================================

void LyricStageRenderer::drawFume(
    NVGcontext* vg,
    float w,
    float h,
    float dtSec,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float timeSec,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor goldCol = foliaGold(pal, 1.0f);
    const NVGcolor creamCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.96f, 0.94f, 0.87f, 1.0f);

    NVGpaint vel = pal.isDaylight
        ? nvgRadialGradient(
            vg, w * 0.5f, h * 0.46f, 90.0f, w * 0.82f,
            nvgRGBA(255, 253, 248, 72), nvgRGBA(236, 240, 248, 134))
        : nvgRadialGradient(
            vg, w * 0.5f, h * 0.46f, 80.0f, w * 0.78f,
            nvgRGBA(8, 12, 24, 88), nvgRGBA(4, 7, 16, 174));
    nvgBeginPath(vg);
    nvgRect(vg, -w * 0.14f, -h * 0.14f, w * 1.28f, h * 1.28f);
    nvgFillPaint(vg, vel);
    nvgFill(vg);

    if (doc.lines.empty() || q.activeIndex < 0 ||
        q.activeIndex >= static_cast<int>(songProgram_.fumeLines.size())) {
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 52.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        drawBloomingGlyph(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "浮叶音乐 · 浮名", creamCol, goldCol, 0.45f, 52.0f);
        nvgRestore(vg);
        return;
    }

    const auto& activePl = songProgram_.fumeLines[static_cast<std::size_t>(q.activeIndex)];
    const float heroFontPx = std::clamp(58.0f * activePl.fontScale, 46.0f, 74.0f);
    auto glyphs = buildTimedGlyphs(vg, doc, q.activeIndex, heroFontPx, activePl.useSerif ? "serif" : "sans");
    float totalW = 0.0f;
    for (const auto& g : glyphs) totalW += g.advance;

    float frontierLocalX = totalW * 0.5f;
    int frontierIdx = -1;
    float accumX = 0.0f;
    for (int i = 0; i < static_cast<int>(glyphs.size()); ++i) {
        if (curSec >= glyphs[i].startSec) {
            frontierIdx = i;
            const double dur = std::max(0.06, glyphs[i].endSec - glyphs[i].startSec);
            const float prog = static_cast<float>(std::clamp((curSec - glyphs[i].startSec) / dur, 0.0, 1.0));
            frontierLocalX = accumX + glyphs[i].advance * prog;
        }
        accumX += glyphs[i].advance;
    }

    const float lineOriginOffsetX = (activePl.align < 0)
        ? 0.0f
        : ((activePl.align > 0) ? -totalW : (-totalW * 0.5f));
    const float targetWorldX = activePl.worldX + lineOriginOffsetX +
        ((totalW > w * 0.72f) ? frontierLocalX : (totalW * 0.5f));
    const float targetWorldY = activePl.worldY;
    const auto* paraSpan = songProgram_.spanForLine(q.activeIndex);
    const float targetZoom = (activePl.role == FumeLineRole::Hero || (paraSpan && paraSpan->isChorus))
        ? (1.03f + smoothBeat_ * 0.015f)
        : (activePl.role == FumeLineRole::PullQuote ? 1.06f : 0.99f);

    if (!fumeCamPrimed_) {
        fumeCamX_ = targetWorldX;
        fumeCamY_ = targetWorldY;
        fumeCamZoom_ = targetZoom;
        fumeCamVelX_ = fumeCamVelY_ = fumeCamZoomVel_ = 0.0f;
        fumeCamPrimed_ = true;
    } else {
        stepDampedSpring2d(fumeCamX_, fumeCamVelX_, targetWorldX, 34.0f, 11.4f, dtSec);
        stepDampedSpring2d(fumeCamY_, fumeCamVelY_, targetWorldY, 38.0f, 12.2f, dtSec);
        stepDampedSpring2d(fumeCamZoom_, fumeCamZoomVel_, targetZoom, 28.0f, 10.6f, dtSec);
    }

    const float paraX = -fumeCamX_ * 0.16f;
    const float paraY = -std::fmod(fumeCamY_ * 0.10f, 260.0f);

    nvgSave(vg);
    nvgTranslate(vg, w * 0.68f + paraX * 0.5f, h * 0.48f + paraY * 0.35f);
    nvgRotate(vg, timeSec * 0.022f);
    nvgBeginPath(vg);
    nvgArc(vg, 0.0f, 0.0f, h * 0.58f, -kPi * 0.75f, kPi * 0.55f, NVG_CW);
    nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, pal.isDaylight ? 0.30f : 0.24f));
    nvgStrokeWidth(vg, 1.15f);
    nvgStroke(vg);
    nvgBeginPath(vg);
    nvgArc(vg, 0.0f, 0.0f, h * 0.84f, -kPi * 0.35f, kPi * 0.28f, NVG_CW);
    nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, pal.isDaylight ? 0.18f : 0.14f));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);
    nvgRestore(vg);

    struct StarSpec { float xRatio; float yRatio; float size; float rot; float alpha; };
    static constexpr StarSpec kStars[3] = {
        {0.11f, 0.32f, 148.0f, -0.22f, 0.28f},
        {0.69f, 0.28f, 174.0f,  0.18f, 0.38f},
        {0.89f, 0.76f, 126.0f, -0.45f, 0.18f},
    };
    for (int i = 0; i < 3; ++i) {
        nvgSave(vg);
        const float sx = w * kStars[i].xRatio + paraX * (0.35f + i * 0.18f);
        const float sy = h * kStars[i].yRatio + std::sin(timeSec * 0.35f + i * 2.1f) * 8.0f;
        nvgTranslate(vg, sx, sy);
        nvgRotate(vg, kStars[i].rot + timeSec * (i == 1 ? 0.04f : -0.03f));
        const float sc = 1.0f + smoothBass_ * 0.09f + smoothBeat_ * 0.05f;
        nvgScale(vg, sc, sc);
        traceFumeSpark(vg, kStars[i].size);
        nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, kStars[i].alpha));
        nvgStrokeWidth(vg, 1.15f);
        nvgStroke(vg);
        nvgRestore(vg);
    }

    nvgBeginPath(vg);
    nvgMoveTo(vg, w * 0.05f, h * 0.74f);
    nvgLineTo(vg, w * 0.40f, h * 0.70f);
    nvgLineTo(vg, w * 0.50f, h * 0.96f);
    nvgStrokeColor(vg, pal.isDaylight ? nvgRGBA(15, 23, 42, 34) : nvgRGBA(255, 255, 255, 24));
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    StageBloomEmitter bloomBuf[4]{};
    int bloomCnt = 0;
    const float camScreenCx = w * 0.50f;
    const float camScreenCy = h * 0.47f + std::sin(timeSec * 0.55f) * 3.5f;

    if (frontierIdx >= 0 && frontierIdx < static_cast<int>(glyphs.size())) {
        float fxLocal = lineOriginOffsetX;
        for (int i = 0; i < frontierIdx; ++i) fxLocal += glyphs[i].advance;
        fxLocal += glyphs[frontierIdx].advance * 0.5f;
        const float screenFx = camScreenCx + (activePl.worldX + fxLocal - fumeCamX_) * fumeCamZoom_;
        const float screenFy = camScreenCy + (activePl.worldY - fumeCamY_) * fumeCamZoom_;
        bloomBuf[bloomCnt++] = {
            std::clamp(screenFx / w, 0.05f, 0.95f),
            std::clamp(screenFy / h, 0.08f, 0.92f),
            0.14f, 0.085f,
            goldCol.r, goldCol.g, goldCol.b,
            0.95f + smoothBeat_ * 0.35f,
            0.0f, 0.65f
        };
        bloomBuf[bloomCnt++] = {
            std::clamp(screenFx / w, 0.05f, 0.95f),
            std::clamp(screenFy / h, 0.08f, 0.92f),
            0.07f, 0.07f,
            1.0f, 0.92f, 0.72f,
            0.65f + smoothBeat_ * 0.30f,
            2.0f, 0.45f
        };
        glFx_.renderBloomPass(vg, 0.0f, 0.0f, w, h, bloomBuf, bloomCnt, pal.isDaylight ? 0.52f : 0.85f, 0.0024f, pal.isDaylight);
    }

    nvgSave(vg);
    nvgTranslate(vg, camScreenCx, camScreenCy);
    nvgScale(vg, fumeCamZoom_, fumeCamZoom_);
    nvgTranslate(vg, -fumeCamX_, -fumeCamY_);

    const int minVis = std::max(0, q.activeIndex - 9);
    const int maxVis = std::min(static_cast<int>(doc.lines.size()) - 1, q.activeIndex + 10);

    for (int li = minVis; li <= maxVis; ++li) {
        if (li == q.activeIndex) continue;
        const auto& pl = songProgram_.fumeLines[static_cast<std::size_t>(li)];
        const auto& ln = doc.lines[static_cast<std::size_t>(li)];
        const float distLines = std::abs(static_cast<float>(li - q.activeIndex));
        const float alpha = std::clamp(0.46f - (distLines - 1.0f) * 0.055f, 0.07f, 0.46f);
        const float fontSz = std::clamp(32.0f * pl.fontScale, 24.0f, 42.0f);

        if (pl.startsParagraph) {
            char chap[16];
            std::snprintf(chap, sizeof(chap), "%02d", pl.paragraphIndex + 1);
            setFontSafe(vg, "sans");
            nvgFontSize(vg, 12.0f);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, alpha * 0.85f));
            nvgText(vg, pl.worldX - 38.0f, pl.worldY - 26.0f, chap, nullptr);
            nvgBeginPath(vg);
            nvgMoveTo(vg, pl.worldX - 18.0f, pl.worldY - 26.0f);
            nvgLineTo(vg, pl.worldX + 68.0f, pl.worldY - 26.0f);
            nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, alpha * 0.55f));
            nvgStrokeWidth(vg, 0.9f);
            nvgStroke(vg);
        }

        setFontSafe(vg, pl.useSerif ? "serif" : "sans");
        nvgFontSize(vg, fontSz);
        const int nvgAlign = (pl.align < 0) ? NVG_ALIGN_LEFT : ((pl.align > 0) ? NVG_ALIGN_RIGHT : NVG_ALIGN_CENTER);
        nvgTextAlign(vg, nvgAlign | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, pal.isDaylight
            ? nvgRGBAf(0.14f, 0.19f, 0.30f, alpha * 0.72f)
            : nvgRGBAf(0.88f, 0.90f, 0.96f, alpha));
        nvgText(vg, pl.worldX, pl.worldY, ln.text.c_str(), nullptr);
    }

    const float lineStartX = activePl.worldX + lineOriginOffsetX;
    const float lineY = activePl.worldY;

    if (frontierIdx >= 0 && frontierIdx < static_cast<int>(glyphs.size()) && !glyphs[frontierIdx].isSpace) {
        float fx = lineStartX;
        for (int i = 0; i < frontierIdx; ++i) fx += glyphs[i].advance;
        const float stampW = std::max(glyphs[frontierIdx].advance * 1.14f, heroFontPx * 0.88f);
        const float stampH = heroFontPx * 0.92f;
        const double dur = std::max(0.08, glyphs[frontierIdx].endSec - glyphs[frontierIdx].startSec);
        const float prog = static_cast<float>(std::clamp((curSec - glyphs[frontierIdx].startSec) / dur, 0.0, 1.0));
        const float dropY = (1.0f - easeOutCubic(std::min(1.0f, prog * 2.6f))) * -20.0f;
        const float stampAlpha = (pal.isDaylight ? 0.34f : 0.76f) * (1.0f - prog * 0.24f);

        nvgBeginPath(vg);
        nvgRect(vg, fx - (stampW - glyphs[frontierIdx].advance) * 0.5f, lineY - stampH * 0.60f + dropY, stampW, stampH);
        nvgFillColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, stampAlpha));
        nvgFill(vg);
    }

    setFontSafe(vg, activePl.useSerif ? "serif" : "sans");
    nvgFontSize(vg, heroFontPx);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    float gx = lineStartX;
    for (int i = 0; i < static_cast<int>(glyphs.size()); ++i) {
        const auto& tg = glyphs[i];
        const float cx = gx + tg.advance * 0.5f;
        gx += tg.advance;
        if (tg.isSpace) continue;

        const double dur = std::max(0.08, tg.endSec - tg.startSec);
        const float prog = static_cast<float>(std::clamp((curSec - tg.startSec) / dur, 0.0, 1.0));
        const bool reached = (curSec >= tg.startSec);
        const float lineFrac = (glyphs.size() > 1) ? static_cast<float>(i) / static_cast<float>(glyphs.size() - 1) : 0.5f;

        if (!reached) {
            nvgFillColor(vg, pal.isDaylight
                ? nvgRGBAf(0.34f, 0.32f, 0.28f, 0.44f)
                : nvgRGBAf(goldCol.r * 0.80f, goldCol.g * 0.70f, goldCol.b * 0.44f, 0.56f));
            nvgText(vg, cx, lineY, tg.ch.c_str(), nullptr);
        } else {
            const float isActiveFactor = (i == frontierIdx) ? 1.0f : std::max(0.28f, 1.0f - static_cast<float>(std::abs(frontierIdx - i)) * 0.16f);
            const NVGcolor coreCol = mixNvg(creamCol, goldCol, std::clamp(lineFrac * 0.55f + (i == frontierIdx ? 0.45f : 0.0f), 0.0f, 1.0f));
            const float glowStr = ((i == frontierIdx) ? (0.86f + 0.14f * std::sin(prog * kPi)) : (0.36f * isActiveFactor)) * (pal.isDaylight ? 0.62f : 1.0f);
            drawBloomingGlyph(vg, cx, lineY, tg.ch.c_str(), coreCol, goldCol, glowStr, heroFontPx);
        }
    }

    nvgRestore(vg);

    drawStageSubtitle(vg, w, h, doc.lines[q.activeIndex].translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 3. Lumiere (绘光) — Volumetric Light Field Shader + 10 Optical Rigs + Lineart + Starfall + Bloom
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
    const NVGcolor ivoryCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.95f, 0.96f, 0.99f, 0.98f);
    const NVGcolor peakGold = pal.isDaylight ? nvgRGBAf(0.86f, 0.42f, 0.04f, 1.0f) : nvgRGBAf(1.0f, 0.92f, 0.58f, 1.0f);

    const auto* paraSpan = songProgram_.spanForLine(q.activeIndex);
    const auto* interlude = songProgram_.activeInterlude(curSec);
    const bool inInterlude = (interlude != nullptr) || doc.lines.empty() || (q.activeIndex < 0);
    const bool isChorus = paraSpan ? paraSpan->isChorus : false;
    const LumiereRigKind rig = paraSpan
        ? paraSpan->lumiereRig
        : static_cast<LumiereRigKind>((static_cast<int>(timeSec / 14.0f) + static_cast<int>(songProgram_.songSeed % 10u)) % 10);

    nvgBeginPath(vg);
    nvgRect(vg, -w * 0.14f, -h * 0.14f, w * 1.28f, h * 1.28f);
    nvgFillColor(vg, pal.isDaylight ? nvgRGBA(246, 249, 255, 64) : nvgRGBA(4, 6, 14, 118));
    nvgFill(vg);

    const auto lightParams = buildLumiereRigParams(
        rig, timeSec, pal, smoothBass_, smoothTreble_, smoothBeat_, isChorus, inInterlude);
    glFx_.renderLumiereLightField(vg, 0.0f, 0.0f, w, h, lightParams);

    drawLumiereLineart(vg, w, h, rig, timeSec, pal, smoothBass_, smoothBeat_);
    drawLumiereStarfallAndMotes(vg, w, h, rig, timeSec, pal, smoothBeat_);

    if (inInterlude) {
        StageBloomEmitter creditGlow[2]{};
        creditGlow[0] = {0.50f, 0.46f, 0.24f, 0.11f, goldCol.r, goldCol.g, goldCol.b, 0.72f + smoothBeat_ * 0.35f, 0.0f, 0.75f};
        creditGlow[1] = {0.50f, 0.46f, 0.12f, 0.12f, 1.0f, 0.94f, 0.78f, 0.55f + smoothBeat_ * 0.40f, 2.0f, 0.55f};
        glFx_.renderBloomPass(vg, 0.0f, 0.0f, w, h, creditGlow, 2, pal.isDaylight ? 0.50f : 0.88f, 0.0028f, pal.isDaylight);

        setFontSafe(vg, "serif");
        nvgFontSize(vg, 48.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        const std::string titleStr = track ? truncateUtf8(track->title, 26) : std::string("浮叶音乐 · 绘光");
        drawBloomingGlyph(vg, w * 0.5f, h * 0.45f, titleStr.c_str(), ivoryCol, goldCol, 0.58f, 48.0f);

        if (track && !track->artist.empty()) {
            setFontSafe(vg, "sans");
            nvgFontSize(vg, 18.0f);
            nvgFillColor(vg, withAlpha(ui.textSecondary, 0.82f));
            nvgText(vg, w * 0.5f, h * 0.53f, truncateUtf8(track->artist, 34).c_str(), nullptr);
        }
        drawLumiereViewfinder(vg, w, h, rig, curSec, pal);
        nvgRestore(vg);
        return;
    }

    float fontPx = isChorus ? 64.0f : 58.0f;
    auto glyphs = buildTimedGlyphs(vg, doc, q.activeIndex, fontPx, "serif");
    float totalW = 0.0f;
    for (const auto& g : glyphs) totalW += g.advance * 1.06f;
    if (totalW > w * 0.82f && totalW > 1.0f) {
        fontPx = std::max(34.0f, fontPx * (w * 0.82f / totalW));
        glyphs = buildTimedGlyphs(vg, doc, q.activeIndex, fontPx, "serif");
        totalW = 0.0f;
        for (const auto& g : glyphs) totalW += g.advance * 1.06f;
    }

    const std::uint32_t lineSeed = songProgram_.songSeed ^ static_cast<std::uint32_t>(q.activeIndex * 193 + 17);
    const float startX = (w - totalW) * 0.5f;
    const float baseY = h * 0.47f + std::sin(timeSec * 0.85f) * 5.0f;
    const float lineTilt = (seededRand(lineSeed, 1) - 0.5f) * 0.055f;
    const float aspect = w / std::max(h, 1.0f);

    StageBloomEmitter bloomBuf[StageGlEffects::kMaxBloomEmitters]{};
    int bloomCnt = 0;
    {
        float scanX = startX;
        for (int i = 0; i < static_cast<int>(glyphs.size()) && bloomCnt < 12; ++i) {
            const auto& tg = glyphs[i];
            const float adv = tg.advance * 1.06f;
            const float cx = scanX + adv * 0.5f;
            scanX += adv;
            if (tg.isSpace) continue;

            const float elapsed = static_cast<float>(curSec - tg.startSec);
            if (elapsed < -0.04f || curSec > tg.endSec + 0.20) continue;

            const float relX = cx - w * 0.5f;
            const float gy = baseY + std::sin(static_cast<float>(i) * 0.65f + timeSec * 1.6f) * 4.5f + relX * lineTilt;
            const float beamLit = sampleBeamIllumination(lightParams, cx / w, gy / h, aspect);
            const double dur = std::max(0.10, tg.endSec - tg.startSec);
            const float env = getClassicGlowEnvelope(static_cast<float>(std::clamp(elapsed / dur, 0.0, 1.0)));

            bloomBuf[bloomCnt++] = {
                std::clamp(cx / w, 0.04f, 0.96f),
                std::clamp(gy / h, 0.08f, 0.92f),
                0.085f + beamLit * 0.03f,
                0.065f + beamLit * 0.02f,
                goldCol.r * 0.85f + 0.15f, goldCol.g * 0.85f + 0.12f, goldCol.b * 0.78f + 0.10f,
                (0.75f + env * 0.55f + beamLit * 0.45f),
                0.0f, 0.62f
            };
            if (env > 0.52f && bloomCnt < 14) {
                bloomBuf[bloomCnt++] = {
                    std::clamp(cx / w, 0.04f, 0.96f),
                    std::clamp(gy / h, 0.08f, 0.92f),
                    0.075f + smoothBeat_ * 0.035f,
                    0.095f + smoothBeat_ * 0.040f,
                    1.0f, 0.94f, 0.76f,
                    (0.55f + smoothBeat_ * 0.45f) * env,
                    2.0f, 0.42f
                };
            }
        }
    }
    if (bloomCnt > 0) {
        glFx_.renderBloomPass(vg, 0.0f, 0.0f, w, h, bloomBuf, bloomCnt, pal.isDaylight ? 0.55f : 0.92f, 0.0032f, pal.isDaylight);
    }

    if ((isChorus || smoothBeat_ > 0.35f) && lineEnterTimer_ > 0.08f) {
        const float echoAlpha = std::clamp((isChorus ? 0.14f : 0.08f) + smoothBeat_ * 0.10f, 0.0f, 0.24f);
        const float echoDrift = 8.0f + smoothBeat_ * 10.0f;
        setFontSafe(vg, "serif");
        nvgFontSize(vg, fontPx * 1.04f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontBlur(vg, 5.5f);
        nvgFillColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, echoAlpha));
        nvgText(vg, w * 0.5f, baseY - echoDrift, doc.lines[q.activeIndex].text.c_str(), nullptr);
        nvgFontBlur(vg, 0.0f);
    }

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
        const bool isActive = (elapsed >= -0.06f && curSec <= tg.endSec + 0.14);
        const float reveal = easeOutCubic((elapsed + 0.06f) / 0.24f);
        if (isWaiting) continue;

        const float relX = cx - w * 0.5f;
        const float waveY = std::sin(static_cast<float>(i) * 0.65f + timeSec * 1.6f) * 4.5f + relX * lineTilt;
        const float gy = baseY + waveY + (1.0f - reveal) * 15.0f;
        const float beamLit = sampleBeamIllumination(lightParams, cx / w, gy / h, aspect);
        const float charRot = (seededRand(lineSeed, static_cast<std::uint32_t>(i * 13 + 5)) - 0.5f) * 0.10f
                            + std::sin(timeSec * 1.2f + static_cast<float>(i)) * 0.022f;

        float scale = 0.86f + 0.14f * easeOutBack(reveal) + beamLit * 0.05f;
        float glow = beamLit * (pal.isDaylight ? 0.18f : 0.34f);
        NVGcolor col = mixNvg(nvgRGBAf(ivoryCol.r, ivoryCol.g, ivoryCol.b, reveal * 0.96f),
                              goldCol, std::clamp(beamLit * 0.35f, 0.0f, 0.45f));

        if (isActive) {
            const float prog = std::clamp(elapsed / static_cast<float>(dur), 0.0f, 1.0f);
            const float env = getClassicGlowEnvelope(prog);
            scale = 1.12f + env * 0.24f + smoothBeat_ * 0.07f;
            glow = (0.78f + env * 0.38f + beamLit * 0.24f) * (pal.isDaylight ? 0.62f : 1.0f);
            col = mixNvg(goldCol, peakGold, env * 0.52f);
        } else {
            const float after = static_cast<float>(curSec - tg.endSec);
            const float cool = std::clamp(1.0f - after / 0.50f, 0.0f, 1.0f);
            if (cool > 0.01f) {
                col = mixNvg(col, goldCol, cool * 0.55f);
                glow = std::max(glow, cool * (pal.isDaylight ? 0.26f : 0.42f));
            }
        }

        nvgSave(vg);
        nvgTranslate(vg, cx, gy);
        nvgRotate(vg, charRot);
        nvgScale(vg, scale, scale);
        nvgFontSize(vg, fontPx);
        drawBloomingGlyph(vg, 0.0f, 0.0f, tg.ch.c_str(), col, goldCol, glow, fontPx);
        nvgRestore(vg);
    }

    drawLumiereViewfinder(vg, w, h, rig, curSec, pal);
    drawStageSubtitle(vg, w, h, doc.lines[q.activeIndex].translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 4. Partita (云阶) — CJK Semantic Multi-Column + Anti-Overlap + GlowWord Spring + GPU Bloom
// ============================================================================

void LyricStageRenderer::drawPartita(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double /*curSec*/,
    const ThemePalette& pal,
    float timeSec,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor goldCol = foliaGold(pal, 1.0f);
    const NVGcolor ivoryCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.94f, 0.95f, 0.97f, 0.96f);
    const NVGcolor peakGold = pal.isDaylight ? nvgRGBAf(0.86f, 0.42f, 0.04f, 1.0f) : nvgRGBAf(1.0f, 0.88f, 0.46f, 1.0f);

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 48.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        drawBloomingGlyph(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "浮叶音乐 · 云阶", ivoryCol, goldCol, 0.45f, 48.0f);
        nvgRestore(vg);
        return;
    }

    const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
    const std::uint32_t lineSeed = songProgram_.songSeed ^ static_cast<std::uint32_t>(q.activeIndex * 271 + 41);
    const auto units = buildCjkSemanticUnits(line, 8);
    const auto slots = computePartitaSlots(units, w, h, lineSeed);
    const int n = std::min<int>({static_cast<int>(units.size()), static_cast<int>(slots.size()), wordPool_.count()});
    const float floatY = std::sin(timeSec * 0.90f) * 8.0f;

    StageBloomEmitter bloomBuf[StageGlEffects::kMaxBloomEmitters]{};
    int bloomCnt = 0;
    for (int i = 0; i < n && bloomCnt < StageGlEffects::kMaxBloomEmitters - 1; ++i) {
        const auto& st = wordPool_.at(i);
        const auto& sl = slots[static_cast<std::size_t>(i)];
        const float px = sl.cx + st.offsetX;
        const float py = sl.cy + st.offsetY + floatY;
        if (st.glowEnvelope > 0.08f) {
            bloomBuf[bloomCnt++] = {
                std::clamp(px / w, 0.04f, 0.96f),
                std::clamp(py / h, 0.08f, 0.92f),
                0.10f * st.scale, 0.065f * st.scale,
                goldCol.r, goldCol.g, goldCol.b,
                st.glowEnvelope * (units[static_cast<std::size_t>(i)].isKeyword ? 1.15f : 0.85f),
                0.0f, 0.65f
            };
        }
        if (st.rippleAge >= 0.0f && bloomCnt < StageGlEffects::kMaxBloomEmitters) {
            const float rt = std::clamp(st.rippleAge / 1.25f, 0.0f, 1.0f);
            const float radN = 0.035f + easeOutCubic(rt) * 0.16f;
            bloomBuf[bloomCnt++] = {
                std::clamp(px / w, 0.04f, 0.96f),
                std::clamp(py / h, 0.08f, 0.92f),
                radN, radN * (w / std::max(h, 1.0f)),
                goldCol.r, goldCol.g, goldCol.b,
                (1.0f - rt) * 0.82f,
                1.0f, 0.35f
            };
        }
    }
    if (bloomCnt > 0) {
        glFx_.renderBloomPass(vg, 0.0f, 0.0f, w, h, bloomBuf, bloomCnt, pal.isDaylight ? 0.52f : 0.88f, 0.0025f, pal.isDaylight);
    }

    setFontSafe(vg, "serif");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

    for (int i = 0; i < n; ++i) {
        const auto& u = units[static_cast<std::size_t>(i)];
        const auto& sl = slots[static_cast<std::size_t>(i)];
        const auto& st = wordPool_.at(i);
        if (st.phase == KineticPhase::Waiting) continue;

        const bool isActive = (st.phase == KineticPhase::Active);
        const float px = sl.cx + st.offsetX;
        const float py = sl.cy + st.offsetY + floatY;

        nvgFontSize(vg, sl.fontSize);
        const float textW = std::max(44.0f, nvgTextBounds(vg, 0.0f, 0.0f, u.text.c_str(), nullptr, nullptr) * st.scale);

        if (st.rippleAge >= 0.0f) {
            const float rt = std::clamp(st.rippleAge / 1.25f, 0.0f, 1.0f);
            const float rr = 26.0f + easeOutCubic(rt) * 145.0f;
            nvgBeginPath(vg);
            nvgCircle(vg, px, py, rr);
            nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, (1.0f - rt) * 0.52f));
            nvgStrokeWidth(vg, 1.4f * (1.0f - rt * 0.5f));
            nvgStroke(vg);
        }

        if (sl.hasCrosshair || isActive) {
            const bool guideLeft = (sl.columnIndex % 2 == 0);
            const float baseY = py + sl.fontSize * st.scale * 0.44f;
            const float leftX = px - textW * 0.52f - 14.0f;
            const float rightX = px + textW * 0.52f + 14.0f;
            const float tickX = guideLeft ? (leftX + 6.0f) : (rightX - 6.0f);
            const NVGcolor guideCol = isActive
                ? nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, 0.85f)
                : (pal.isDaylight ? nvgRGBA(15, 23, 42, 62) : nvgRGBA(255, 255, 255, 56));

            nvgBeginPath(vg);
            nvgMoveTo(vg, leftX, baseY);
            nvgLineTo(vg, rightX, baseY);
            nvgMoveTo(vg, tickX, baseY + 10.0f);
            nvgLineTo(vg, tickX, baseY - 22.0f);
            nvgStrokeColor(vg, guideCol);
            nvgStrokeWidth(vg, isActive ? 1.35f : 1.0f);
            nvgStroke(vg);
        }

        const NVGcolor coreCol = isActive
            ? mixNvg(goldCol, peakGold, st.glowEnvelope * 0.50f)
            : mixNvg(ivoryCol, goldCol, st.glowEnvelope * 0.45f);
        const float glowStr = std::clamp(st.glowEnvelope * (isActive ? 1.05f : 0.42f), 0.0f, 1.1f) * (pal.isDaylight ? 0.62f : 1.0f);

        nvgSave(vg);
        nvgTranslate(vg, px, py);
        nvgRotate(vg, sl.restAngle + st.rotationDeg * (kPi / 180.0f));
        nvgScale(vg, st.scale, st.scale);
        nvgFontSize(vg, sl.fontSize);
        drawBloomingGlyph(vg, 0.0f, 0.0f, u.text.c_str(), coreCol, goldCol, glowStr, sl.fontSize);
        nvgRestore(vg);
    }

    drawStageSubtitle(vg, w, h, line.translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 5. Cadenza (心象) — Collision-Avoiding Constellation + 30%/70% 10Hz Envelope + Depth Blur + Bloom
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
    const NVGcolor ivoryCol = pal.isDaylight ? ui.textPrimary : nvgRGBAf(0.92f, 0.94f, 0.98f, 0.96f);
    const NVGcolor peakGold = pal.isDaylight ? nvgRGBAf(0.86f, 0.42f, 0.04f, 1.0f) : nvgRGBAf(1.0f, 0.91f, 0.56f, 1.0f);

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 48.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        drawBloomingGlyph(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "浮叶音乐 · 心象", ivoryCol, goldCol, 0.45f, 48.0f);
        nvgRestore(vg);
        return;
    }

    const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
    const std::uint32_t lineSeed = songProgram_.songSeed ^ static_cast<std::uint32_t>(q.activeIndex * 353 + 19);
    const auto units = buildCjkSemanticUnits(line, 8);
    const auto slots = computeCadenzaSlots(units, w, h, lineSeed);
    const int n = std::min<int>({static_cast<int>(units.size()), static_cast<int>(slots.size()), wordPool_.count()});

    struct NodePos { float x, y, env; bool visible, active; };
    std::vector<NodePos> nodes(static_cast<std::size_t>(n));
    StageBloomEmitter bloomBuf[StageGlEffects::kMaxBloomEmitters]{};
    int bloomCnt = 0;

    for (int i = 0; i < n; ++i) {
        const auto& u = units[static_cast<std::size_t>(i)];
        const auto& sl = slots[static_cast<std::size_t>(i)];
        const auto& st = wordPool_.at(i);
        const bool vis = (st.phase != KineticPhase::Waiting);
        const bool act = (st.phase == KineticPhase::Active);
        const float floatX = std::sin(timeSec * 0.72f + sl.orbitAngle) * (7.0f + sl.depth * 3.0f);
        const float floatY = std::cos(timeSec * 0.64f + sl.orbitAngle * 1.3f) * (8.0f + sl.depth * 3.0f);
        const float px = sl.cx + st.offsetX * 0.65f + floatX;
        const float py = sl.cy + st.offsetY * 0.65f + floatY;

        float env = 0.0f;
        if (act) {
            const double dur = std::max(0.16, u.endSec - u.startSec);
            const float prog = static_cast<float>(std::clamp((curSec - u.startSec) / dur, 0.0, 1.0));
            env = getCadenzaEnvelope(prog, timeSec);
        } else if (st.phase == KineticPhase::Passed) {
            const float after = static_cast<float>(curSec - u.endSec);
            env = std::clamp(1.0f - after / 1.35f, 0.0f, 1.0f) * 0.36f;
        }
        nodes[static_cast<std::size_t>(i)] = {px, py, env, vis, act};

        if (vis && (env > 0.12f || sl.isHero) && bloomCnt < StageGlEffects::kMaxBloomEmitters) {
            bloomBuf[bloomCnt++] = {
                std::clamp(px / w, 0.04f, 0.96f),
                std::clamp(py / h, 0.08f, 0.92f),
                sl.isHero ? 0.13f : 0.09f,
                sl.isHero ? 0.09f : 0.065f,
                goldCol.r, goldCol.g, goldCol.b,
                std::max(env * 1.10f, sl.isHero ? 0.42f : 0.0f),
                0.0f, 0.70f
            };
        }
    }

    if (bloomCnt > 0) {
        glFx_.renderBloomPass(vg, 0.0f, 0.0f, w, h, bloomBuf, bloomCnt, pal.isDaylight ? 0.48f : 0.86f, 0.0026f, pal.isDaylight);
    }

    for (int i = 0; i + 1 < n; ++i) {
        const auto& a = nodes[static_cast<std::size_t>(i)];
        const auto& b = nodes[static_cast<std::size_t>(i + 1)];
        if (!a.visible || !b.visible) continue;
        const float filAlpha = (a.active || b.active) ? 0.30f : 0.13f;
        nvgBeginPath(vg);
        nvgMoveTo(vg, a.x, a.y);
        nvgLineTo(vg, b.x, b.y);
        nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, filAlpha));
        nvgStrokeWidth(vg, 0.9f);
        nvgStroke(vg);
    }

    setFontSafe(vg, "serif");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

    for (int i = 0; i < n; ++i) {
        const auto& nd = nodes[static_cast<std::size_t>(i)];
        if (!nd.visible) continue;
        const auto& u = units[static_cast<std::size_t>(i)];
        const auto& sl = slots[static_cast<std::size_t>(i)];
        const auto& st = wordPool_.at(i);

        if (nd.active || sl.isHero) {
            const float ringR = sl.fontSize * st.scale * (sl.isHero ? 0.94f : 0.78f);
            const float ringAlpha = nd.active ? (0.48f + smoothBeat_ * 0.28f) : 0.24f;
            nvgBeginPath(vg);
            nvgCircle(vg, nd.x, nd.y, ringR);
            nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, ringAlpha));
            nvgStrokeWidth(vg, nd.active ? 1.35f : 0.95f);
            nvgStroke(vg);

            if (sl.isHero) {
                nvgBeginPath(vg);
                nvgCircle(vg, nd.x, nd.y, ringR * 1.24f);
                nvgStrokeColor(vg, nvgRGBAf(goldCol.r, goldCol.g, goldCol.b, ringAlpha * 0.45f));
                nvgStrokeWidth(vg, 0.85f);
                nvgStroke(vg);

                const float dotA = timeSec * 0.95f + sl.orbitAngle;
                nvgBeginPath(vg);
                nvgCircle(vg, nd.x + std::cos(dotA) * ringR * 1.24f, nd.y + std::sin(dotA) * ringR * 1.24f, 2.8f);
                nvgFillColor(vg, nvgRGBAf(peakGold.r, peakGold.g, peakGold.b, 0.88f));
                nvgFill(vg);
            }
        }

        const float depthAlpha = (sl.depth >= 1.5f && !nd.active) ? 0.66f : 0.96f;
        const NVGcolor coreCol = nd.active
            ? mixNvg(goldCol, peakGold, nd.env * 0.55f)
            : mixNvg(nvgRGBAf(ivoryCol.r, ivoryCol.g, ivoryCol.b, depthAlpha), goldCol, nd.env * 0.65f);
        const float glowStr = nd.env * (nd.active ? 1.05f : 0.50f) * (pal.isDaylight ? 0.62f : 1.0f);

        nvgSave(vg);
        nvgTranslate(vg, nd.x, nd.y);
        nvgRotate(vg, st.rotationDeg * (kPi / 180.0f));
        nvgScale(vg, st.scale, st.scale);
        nvgFontSize(vg, sl.fontSize);
        if (sl.depth >= 1.5f && !nd.active) {
            nvgFontBlur(vg, 2.2f);
            nvgFillColor(vg, coreCol);
            nvgText(vg, 0.0f, 0.0f, u.text.c_str(), nullptr);
            nvgFontBlur(vg, 0.0f);
        } else {
            drawBloomingGlyph(vg, 0.0f, 0.0f, u.text.c_str(), coreCol, goldCol, glowStr, sl.fontSize);
        }
        nvgRestore(vg);
    }

    drawStageSubtitle(vg, w, h, line.translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 6. Pendolo (时计) — Watchmaker Clockwork + Under-Damped Detent + Active Sweep + 「仿真鼓面」 Beat FX
// ============================================================================

void LyricStageRenderer::drawPendolo(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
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

    // 2. Real Drum-Driven 「仿真鼓面」 Physics Modulators (Kick bulge + shake, Snare tilt, Hi-Hat shimmer)
    const float drumScale = 1.0f + pendoloDrumBulge_;
    const float centerX = w * 0.145f + pendoloShakeX_;
    const float centerY = h * 0.50f + pendoloShakeY_;
    const float baseRadius = h * 0.43f * drumScale;
    const float lyricRingRadius = baseRadius * 1.18f;
    const float escAngle = pendoloEscapement_ + pendoloDetentAngle_ * 0.85f;
    const float bassOsc = std::sin(timeSec * 4.5f) * (0.28f + smoothBass_ * 0.85f + smoothKick_ * 0.55f);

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

    const NVGcolor pPrim = ui.textPrimary;
    const NVGcolor pAcc = pal.isDaylight
        ? mixNvg(nvgRGBAf(0.14f, 0.36f, 0.74f, 1.0f), ui.accent, 0.45f)
        : mixNvg(nvgRGBAf(0.62f, 0.78f, 0.92f, 1.0f), toNvg(pal.accent, 1.0f), 0.45f);
    const NVGcolor goldCol = foliaGold(pal, 1.0f);
    const NVGcolor jewelFlashCol = mixNvg(pAcc, nvgRGBAf(1.0f, 0.34f, 0.46f, 1.0f), std::clamp(smoothKick_ * 0.85f, 0.0f, 0.85f));
    const float lineBoost = pal.isDaylight ? 1.18f : 1.0f;
    auto colA = [lineBoost](NVGcolor c, float a) {
        return nvgRGBAf(c.r, c.g, c.b, std::clamp(a * lineBoost, 0.0f, 1.0f));
    };

    // 2.0 GPU Radial Drumhead dB Shockwave Halo on Kick Hits!
    if (pendoloShockAge_ >= 0.0f || smoothKick_ > 0.16f) {
        StageBloomEmitter drumEmit[2]{};
        int ec = 0;
        if (smoothKick_ > 0.14f) {
            drumEmit[ec++] = {
                std::clamp(centerX / w, 0.02f, 0.95f),
                std::clamp(centerY / h, 0.05f, 0.95f),
                (baseRadius * 1.12f) / w,
                (baseRadius * 1.12f) / h,
                pAcc.r * 0.7f + 0.3f, pAcc.g * 0.7f + 0.25f, pAcc.b * 0.8f + 0.2f,
                smoothKick_ * 0.85f,
                1.0f, 0.55f
            };
        }
        if (pendoloShockAge_ >= 0.0f) {
            const float st = std::clamp(pendoloShockAge_ / 0.60f, 0.0f, 1.0f);
            const float shockR = baseRadius * (0.94f + easeOutCubic(st) * 0.52f);
            drumEmit[ec++] = {
                std::clamp(centerX / w, 0.02f, 0.95f),
                std::clamp(centerY / h, 0.05f, 0.95f),
                shockR / w, shockR / h,
                goldCol.r, goldCol.g, goldCol.b,
                (1.0f - st) * 0.95f,
                1.0f, 0.32f
            };
        }
        if (ec > 0) {
            glFx_.renderBloomPass(vg, 0.0f, 0.0f, w, h, drumEmit, ec, pal.isDaylight ? 0.52f : 0.90f, 0.0020f, pal.isDaylight);
        }
    }

    // Apply off-center Snare torsional tilt cleanly to the entire horological assembly
    nvgSave(vg);
    if (std::abs(pendoloSnareTilt_) > 0.0004f) {
        nvgTranslate(vg, centerX, centerY);
        nvgSkewY(vg, pendoloSnareTilt_);
        nvgTranslate(vg, -centerX, -centerY);
    }

    NVGpaint dialGlow = pal.isDaylight
        ? nvgRadialGradient(
            vg, centerX, centerY, 0.0f, gradientR,
            nvgRGBAf(pAcc.r, pAcc.g, pAcc.b, 0.12f + smoothKick_ * 0.10f),
            nvgRGBA(255, 255, 255, 0))
        : nvgRadialGradient(
            vg, centerX, centerY, 0.0f, gradientR,
            nvgRGBAf(pal.orbPrimary.r * 0.48f, pal.orbPrimary.g * 0.58f, pal.orbPrimary.b * 0.68f, 0.52f + smoothKick_ * 0.22f),
            nvgRGBA(0, 0, 0, 0));
    nvgBeginPath(vg);
    nvgCircle(vg, centerX, centerY, gradientR);
    nvgFillPaint(vg, dialGlow);
    nvgFill(vg);

    if (coverHandle > 0) {
        nvgSave(vg);
        nvgBeginPath(vg);
        nvgCircle(vg, centerX, centerY, coverRadius);
        nvgFillPaint(vg, nvgImagePattern(
            vg, centerX - coverRadius, centerY - coverRadius,
            coverRadius * 2.0f, coverRadius * 2.0f, 0.0f, coverHandle, pal.isDaylight ? 0.34f : 0.46f));
        nvgFill(vg);
        nvgRestore(vg);
    }

    const float ringMults[5] = {0.30f, 0.60f, 0.85f, 1.15f, 1.40f};
    for (int ri = 0; ri < 5; ++ri) {
        const bool isHihatRing = (ri == 2 || ri == 3);
        const float hiBoost = isHihatRing ? (smoothHihat_ * 0.48f) : 0.0f;
        nvgBeginPath(vg);
        nvgCircle(vg, centerX, centerY, baseRadius * ringMults[ri]);
        nvgStrokeColor(vg, hiBoost > 0.08f
            ? colA(mixNvg(pPrim, pAcc, 0.7f), 0.18f + hiBoost)
            : colA(pPrim, 0.16f));
        nvgStrokeWidth(vg, 1.0f + hiBoost * 1.4f);
        nvgStroke(vg);
    }

    const float outerTickR = baseRadius * 1.15f;
    for (int i = 0; i < 60; ++i) {
        const float a = static_cast<float>(i) * (kTwoPi / 60.0f) + escAngle * 0.2f;
        const bool major = (i % 5 == 0);
        const float hiLen = smoothHihat_ * (major ? 6.0f : 4.5f);
        const float len = (major ? 12.0f : 6.0f) + hiLen;
        nvgBeginPath(vg);
        nvgMoveTo(vg, centerX + outerTickR * std::cos(a), centerY + outerTickR * std::sin(a));
        nvgLineTo(vg, centerX + (outerTickR + len) * std::cos(a), centerY + (outerTickR + len) * std::sin(a));
        nvgStrokeColor(vg, major
            ? colA(pAcc, 0.42f + smoothHihat_ * 0.52f)
            : colA(mixNvg(pPrim, pAcc, smoothHihat_ * 0.7f), 0.18f + smoothHihat_ * 0.46f));
        nvgStrokeWidth(vg, (major ? 1.5f : 1.0f) + smoothHihat_ * 0.7f);
        nvgStroke(vg);
    }

    drawGearTeeth(vg, centerX, centerY, baseRadius + 8.0f, 36, 10.0f, escAngle, colA(pAcc, 0.58f + smoothKick_ * 0.26f), 2.0f, true, colA(pAcc, 0.08f + smoothKick_ * 0.06f));
    drawSpokedWheel(vg, centerX, centerY, baseRadius * 0.20f, baseRadius * 0.85f, 6, escAngle, colA(pPrim, 0.40f), 1.6f);

    nvgStrokeColor(vg, colA(pPrim, 0.22f + smoothHihat_ * 0.28f));
    nvgStrokeWidth(vg, 0.9f + smoothHihat_ * 0.5f);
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
    nvgStrokeColor(vg, colA(pPrim, 0.28f + smoothHihat_ * 0.22f));
    nvgStrokeWidth(vg, 0.9f);
    for (int i = 0; i < 12; ++i) {
        const float a = static_cast<float>(i) * (kTwoPi / 12.0f) + escAngle;
        nvgBeginPath(vg);
        nvgCircle(vg, centerX + rivetR * std::cos(a), centerY + rivetR * std::sin(a), 2.3f);
        nvgStroke(vg);
    }

    // 2.5 Center Sun Pinion (12 teeth) + Jewel Bearing
    drawGearTeeth(vg, centerX, centerY, baseRadius * 0.22f, 12, 6.0f, -escAngle * 2.5f, colA(pAcc, 0.72f), 1.9f, false, colA(pAcc, 0.0f));
    drawJewel(vg, centerX, centerY, 4.5f + smoothKick_ * 1.5f, 2.4f, colA(jewelFlashCol, 0.74f + smoothKick_ * 0.25f), colA(jewelFlashCol, 0.42f), 1.3f, 0.9f);

    // 2.6 Three Orbiting Planetary Gears (14 teeth)
    const float orbitBase = escAngle * 0.4f;
    for (int p = 0; p < 3; ++p) {
        const float pa = orbitBase + static_cast<float>(p) * (kTwoPi / 3.0f);
        const float px = centerX + orbitR * std::cos(pa);
        const float py = centerY + orbitR * std::sin(pa);
        drawGearTeeth(vg, px, py, planetR, 14, 5.0f, -escAngle * 3.0f + p * 0.5f, colA(pPrim, 0.28f), 1.5f, false, colA(pPrim, 0.0f));
        drawJewel(vg, px, py, 3.5f + smoothKick_ * 1.1f, 1.8f, colA(jewelFlashCol, 0.68f + smoothKick_ * 0.28f), colA(jewelFlashCol, 0.34f), 1.1f, 0.7f);
    }

    // 2.7 Upper Balance Wheel (20 teeth) + 3.5-coil Bass-Oscillating Hairspring (游丝)
    const float balAngle = timeSec * 0.12f - pendoloSnareTilt_ * 4.5f;
    drawGearTeeth(vg, balanceCx, balanceCy, balanceR, 20, 7.0f, balAngle, colA(pAcc, 0.72f), 1.9f, true, colA(pAcc, 0.10f));
    nvgBeginPath(vg);
    nvgCircle(vg, balanceCx, balanceCy, balanceR * 0.52f);
    nvgStrokeColor(vg, colA(pPrim, 0.32f));
    nvgStrokeWidth(vg, 1.6f);
    nvgStroke(vg);
    drawHairspring(vg, balanceCx, balanceCy, balanceR * 0.56f, balanceR * 0.88f, 3.5f, bassOsc * 0.6f + balAngle * 0.3f, colA(pAcc, 0.38f + smoothKick_ * 0.28f), 0.95f);
    drawJewel(vg, balanceCx, balanceCy, 3.5f + smoothKick_ * 1.0f, 1.8f, colA(jewelFlashCol, 0.70f), colA(jewelFlashCol, 0.32f), 1.0f, 0.7f);

    // 2.8 Lower Meshing Transmission Gear (24 teeth) + 5 spokes + Geneva stripes
    const float transAngle = -escAngle * 1.4f;
    drawGearTeeth(vg, transCx, transCy, transR, 24, 7.0f, transAngle, colA(pPrim, 0.44f), 1.7f, false, colA(pPrim, 0.0f));
    drawSpokedWheel(vg, transCx, transCy, transR * 0.25f, transR * 0.85f, 5, transAngle, colA(pPrim, 0.32f), 1.4f);
    drawJewel(vg, transCx, transCy, 3.5f + smoothKick_ * 1.0f, 1.8f, colA(jewelFlashCol, 0.68f), colA(jewelFlashCol, 0.32f), 1.0f, 0.7f);

    // 2.9 Seconds Gear (15 teeth ticking each second!) + Idler Pinion (10 teeth)
    drawGearTeeth(vg, secondGearCx, secondGearCy, secondGearR, 15, 5.0f, pendoloSecondAngle_ + pendoloDetentAngle_, colA(pAcc, 0.64f), 1.6f, true, colA(pAcc, 0.07f));
    drawSpokedWheel(vg, secondGearCx, secondGearCy, secondGearR * 0.28f, secondGearR * 0.76f, 4, -pendoloSecondAngle_, colA(pPrim, 0.30f), 1.2f);
    drawJewel(vg, secondGearCx, secondGearCy, 2.8f, 1.5f, colA(jewelFlashCol, 0.64f), colA(jewelFlashCol, 0.30f), 0.9f, 0.6f);

    drawGearTeeth(vg, idlerCx, idlerCy, idlerR, 10, 3.5f, escAngle * 2.2f, colA(pPrim, 0.30f), 1.2f, false, colA(pPrim, 0.0f));
    drawJewel(vg, idlerCx, idlerCy, 2.2f, 1.2f, colA(jewelFlashCol, 0.64f), colA(jewelFlashCol, 0.30f), 0.8f, 0.5f);

    // 2.10 Focal Axis Alignment Arrow pointing cleanly at 3 o'clock toward active lyric!
    nvgBeginPath(vg);
    nvgMoveTo(vg, centerX + baseRadius * 0.80f, centerY);
    nvgLineTo(vg, centerX + focalAxisEndRadius, centerY);
    nvgStrokeColor(vg, colA(pAcc, 0.78f + smoothBeat_ * 0.20f));
    nvgStrokeWidth(vg, 2.0f);
    nvgStroke(vg);

    const float arrowX = centerX + focalAxisEndRadius;
    nvgBeginPath(vg);
    nvgMoveTo(vg, arrowX, centerY - 4.5f);
    nvgLineTo(vg, arrowX + 9.0f, centerY);
    nvgLineTo(vg, arrowX, centerY + 4.5f);
    nvgClosePath(vg);
    nvgFillColor(vg, colA(pAcc, 0.88f));
    nvgFill(vg);

    nvgRestore(vg); // exit Snare torsional tilt before crisp typography

    // 3. Radially Arranged Curved Lyric Dial + PendoloActiveLyricSweep Per-Grapheme Sweep & Keyword Run
    if (doc.lines.empty()) {
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 30.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, centerX + lyricRingRadius + 16.0f, centerY, track ? track->title.c_str() : "浮叶音乐 · 时计", nullptr);
        nvgRestore(vg);
        return;
    }

    const float degStep = 0.245f; // ~14 degrees per line around the watch dial
    for (int i = 0; i < static_cast<int>(doc.lines.size()); ++i) {
        const float rel = static_cast<float>(i) - smoothLinePos_;
        if (std::abs(rel) > 4.2f) continue;

        const float angle = rel * degStep + pendoloDetentAngle_ * 0.45f;
        const bool isActive = (i == q.activeIndex);
        const float dist = std::abs(rel);
        const float alpha = isActive ? 1.0f : std::clamp(0.48f - dist * 0.10f, 0.10f, 0.48f);
        const float fontSize = isActive ? 39.0f : std::max(20.0f, 27.0f - dist * 2.2f);

        nvgSave(vg);
        nvgTranslate(vg, centerX, centerY);
        nvgRotate(vg, angle);
        nvgTranslate(vg, lyricRingRadius + (isActive ? 18.0f : 10.0f), 0.0f);

        if (isActive) {
            auto glyphs = buildTimedGlyphs(vg, doc, i, fontSize, "sans");
            int kwStart = 0, kwEnd = 0;
            pickPendoloKeywordRange(
                doc.lines[static_cast<std::size_t>(i)],
                songProgram_.songSeed ^ static_cast<std::uint32_t>(i * 97),
                kwStart, kwEnd);

            const float maxLineW = std::max(240.0f, w - (centerX + lyricRingRadius + 46.0f));
            float totalW = 0.0f;
            for (const auto& tg : glyphs) totalW += tg.advance;
            const float fitScale = (totalW > maxLineW && totalW > 1.0f) ? (maxLineW / totalW) : 1.0f;

            setFontSafe(vg, "sans");
            nvgFontSize(vg, fontSize * fitScale);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

            float gx = 0.0f;
            for (int gi = 0; gi < static_cast<int>(glyphs.size()); ++gi) {
                const auto& tg = glyphs[static_cast<std::size_t>(gi)];
                const float adv = tg.advance * fitScale;
                const float gcx = gx + adv * 0.5f;
                gx += adv;
                if (tg.isSpace) continue;

                const bool isKw = (gi >= kwStart && gi < kwEnd);
                const double dur = std::max(0.08, tg.endSec - tg.startSec);
                const float sweep = static_cast<float>(std::clamp((curSec - tg.startSec) / dur, 0.0, 1.0));
                const bool reached = (curSec >= tg.startSec);

                if (!reached) {
                    nvgFillColor(vg, withAlpha(isKw ? goldCol : ui.textPrimary, isKw ? 0.44f : 0.34f));
                    nvgText(vg, gcx, 0.0f, tg.ch.c_str(), nullptr);
                } else {
                    const NVGcolor litCol = isKw
                        ? mixNvg(goldCol, ui.textPrimary, 0.18f)
                        : mixNvg(pAcc, ui.textPrimary, 0.65f);
                    const float gPulse = (sweep > 0.0f && sweep < 1.0f) ? std::sin(sweep * kPi) : 0.0f;
                    const float glow = (isKw ? 0.52f : 0.26f) + gPulse * 0.45f;
                    drawBloomingGlyph(vg, gcx, -gPulse * 2.5f, tg.ch.c_str(), litCol, isKw ? goldCol : pAcc, glow * (pal.isDaylight ? 0.55f : 1.0f), fontSize * fitScale);
                }
            }

            if (!doc.lines[static_cast<std::size_t>(i)].translation.empty()) {
                setFontSafe(vg, "sans");
                nvgFontSize(vg, 18.0f);
                nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                nvgFillColor(vg, withAlpha(ui.textSecondary, 0.78f));
                nvgText(vg, 0.0f, 34.0f, truncateUtf8(doc.lines[static_cast<std::size_t>(i)].translation, 32).c_str(), nullptr);
            }
        } else {
            setFontSafe(vg, "sans");
            nvgFontSize(vg, fontSize);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, withAlpha(ui.textPrimary, alpha));
            nvgText(vg, 0.0f, 0.0f, truncateUtf8(doc.lines[static_cast<std::size_t>(i)].text, 26).c_str(), nullptr);
        }
        nvgRestore(vg);
    }

    nvgRestore(vg);
}

// ============================================================================
// 7. Tilt (倾诉) — Probabilistic 1..4 Line Stack + True Italic Skew + Alternating Stagger + CharPulse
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

    nvgSave(vg);
    nvgTranslate(vg, w * 0.42f, h * 0.27f);
    nvgRotate(vg, -0.14f);
    nvgStrokeColor(vg, pal.isDaylight ? nvgRGBA(15, 23, 42, 42) : nvgRGBA(255, 255, 255, 34));
    nvgStrokeWidth(vg, 1.3f);
    for (int k = 0; k < 3; ++k) {
        nvgBeginPath(vg);
        const float ox = static_cast<float>(k) * 18.0f;
        for (int s = 0; s <= 18; ++s) {
            const float t = static_cast<float>(s) / 18.0f;
            const float x = ox + std::sin(t * kTwoPi * 1.4f + timeSec * 1.6f + k) * (4.5f + smoothBeat_ * 2.5f);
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
        nvgText(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "浮叶音乐 · 倾诉", nullptr);
        nvgRestore(vg);
        return;
    }

    const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
    const std::uint32_t lineSeed = songProgram_.songSeed ^ static_cast<std::uint32_t>(q.activeIndex * 419 + 23);
    const auto displayRows = splitTiltDisplayLines(line, lineSeed);
    const int rowCount = static_cast<int>(displayRows.size());
    if (rowCount == 0) {
        nvgRestore(vg);
        return;
    }

    const float baseFontPx = (rowCount >= 4) ? 54.0f : ((rowCount == 3) ? 62.0f : 70.0f);
    auto allGlyphs = buildTimedGlyphs(vg, doc, q.activeIndex, baseFontPx, "sans");

    std::vector<std::vector<TimedGlyph>> rows;
    rows.reserve(static_cast<std::size_t>(rowCount));
    std::size_t cursor = 0;
    for (int r = 0; r < rowCount; ++r) {
        const auto rowCps = splitUtf8Codepoints(displayRows[static_cast<std::size_t>(r)]);
        int targetNonSpace = 0;
        for (const auto& c : rowCps) {
            if (!isSpaceGlyph(c)) ++targetNonSpace;
        }
        std::vector<TimedGlyph> slice;
        int taken = 0;
        while (cursor < allGlyphs.size() && (taken < targetNonSpace || r == rowCount - 1)) {
            if (slice.empty() && allGlyphs[cursor].isSpace) {
                ++cursor;
                continue;
            }
            slice.push_back(allGlyphs[cursor]);
            if (!allGlyphs[cursor].isSpace) ++taken;
            ++cursor;
        }
        while (!slice.empty() && slice.back().isSpace) slice.pop_back();
        if (!slice.empty()) rows.push_back(std::move(slice));
    }
    if (rows.empty()) {
        nvgRestore(vg);
        return;
    }

    const int tiltRowIdx = static_cast<int>(rows.size()) - 1;
    const bool shortLastLine = (rows.size() >= 2 && rows.back().size() <= 4);
    const float rowStride = (rows.size() >= 4) ? 78.0f : 92.0f;
    const float startY = h * 0.45f - static_cast<float>(rows.size() - 1) * rowStride * 0.5f;

    {
        const float tiltCy = startY + static_cast<float>(tiltRowIdx) * rowStride;
        StageBloomEmitter tiltGlow[1] = {{
            0.50f, std::clamp(tiltCy / h, 0.12f, 0.88f),
            shortLastLine ? 0.18f : 0.28f, 0.08f,
            skyCol.r, skyCol.g, skyCol.b,
            0.62f + smoothBeat_ * 0.35f,
            0.0f, 0.72f
        }};
        glFx_.renderBloomPass(vg, 0.0f, 0.0f, w, h, tiltGlow, 1, pal.isDaylight ? 0.44f : 0.76f, 0.0022f, pal.isDaylight);
    }

    setFontSafe(vg, "sans");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        const auto& row = rows[static_cast<std::size_t>(r)];
        if (row.empty()) continue;

        const double rowStart = row.front().startSec;
        if (curSec < rowStart - 0.14) continue;
        const float rowEnter = easeOutCubic(static_cast<float>(curSec - (rowStart - 0.14)) / 0.28f);

        const bool isTilt = (r == tiltRowIdx);
        const float emphasisScale = (isTilt && shortLastLine) ? 1.18f : (isTilt ? 1.08f : 1.0f);
        float rowScale = emphasisScale;
        float rowW = 0.0f;
        for (const auto& tg : row) rowW += tg.advance * (isTilt ? 1.10f : 1.02f) * emphasisScale;
        if (rowW > w * 0.84f && rowW > 1.0f) {
            rowScale *= (w * 0.84f) / rowW;
            rowW = w * 0.84f;
        }

        const float cy = startY + static_cast<float>(r) * rowStride + (1.0f - rowEnter) * 18.0f;
        float gx = (w - rowW) * 0.5f;

        for (int gi = 0; gi < static_cast<int>(row.size()); ++gi) {
            const auto& tg = row[static_cast<std::size_t>(gi)];
            const float adv = tg.advance * (isTilt ? 1.10f : 1.02f) * rowScale;
            const float cx = gx + adv * 0.5f;
            gx += adv;
            if (tg.isSpace) continue;

            const double rawDur = std::max(tg.endSec - tg.startSec, 0.10);
            const double dur = std::clamp(rawDur, 0.20, 0.90);
            const double elapsed = curSec - tg.startSec;
            float pulse = 0.0f;
            if (elapsed >= 0.0) {
                const float charProg = static_cast<float>(std::clamp(elapsed / dur, 0.0, 1.0));
                pulse = (elapsed <= dur)
                    ? getCharPulseIntensity(charProg, timeSec)
                    : (0.24f * std::clamp(1.0f - static_cast<float>((elapsed - dur) / (dur * 1.4)), 0.0f, 1.0f));
            }

            const float altY = isTilt ? (((gi % 2 == 0) ? -8.5f : 8.5f) - pulse * 5.5f) : (-pulse * 3.5f);
            const float microRot = isTilt ? (((gi % 2 == 0) ? -0.045f : 0.045f) * (1.0f + pulse * 0.4f)) : 0.0f;
            const float charScale = rowScale * (1.0f + pulse * 0.10f + (isTilt ? smoothBeat_ * 0.04f : 0.0f));

            nvgSave(vg);
            nvgTranslate(vg, cx, cy + altY);
            if (isTilt) nvgSkewX(vg, -0.22f);
            if (std::abs(microRot) > 0.001f) nvgRotate(vg, microRot);
            nvgScale(vg, charScale, charScale);
            nvgFontSize(vg, baseFontPx);
            const NVGcolor coreCol = isTilt
                ? nvgRGBAf(skyCol.r, skyCol.g, skyCol.b, rowEnter)
                : nvgRGBAf(whiteCol.r, whiteCol.g, whiteCol.b, rowEnter);
            const float glowMul = pal.isDaylight ? 0.55f : 1.0f;
            drawBloomingGlyph(vg, 0.0f, 0.0f, tg.ch.c_str(), coreCol, isTilt ? skyCol : ui.accent,
                              pulse * (isTilt ? 0.72f : 0.34f) * glowMul, baseFontPx);
            nvgRestore(vg);
        }
    }

    drawStageSubtitle(vg, w, h, line.translation, pal);
    nvgRestore(vg);
}

// ============================================================================
// 8. Cappella (群唱) — Multi-Speaker Stylized Vector Personas + Stickers + Elastic Chat Bubbles
// ============================================================================

void LyricStageRenderer::drawCappella(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float timeSec,
    int /*coverHandle*/,
    const std::optional<Track>& track,
    FoliaAppController& app) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);
    const NVGcolor bubbleSky = pal.isDaylight
        ? mixNvg(nvgRGBAf(0.14f, 0.46f, 0.88f, 1.0f), ui.accent, 0.25f)
        : mixNvg(nvgRGBAf(0.42f, 0.76f, 0.90f, 1.0f), toNvg(pal.accent, 1.0f), 0.22f);
    const NVGcolor bubblePassed = pal.isDaylight
        ? nvgRGBA(255, 255, 255, 232)
        : mixNvg(nvgRGBAf(0.44f, 0.64f, 0.76f, 1.0f), toNvg(pal.orbHighlight, 1.0f), 0.18f);

    if (doc.lines.empty() || q.activeIndex < 0) {
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 34.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, w * 0.5f, h * 0.46f, track ? track->title.c_str() : "浮叶音乐 · 群唱", nullptr);
        nvgRestore(vg);
        return;
    }

    const auto activeAcc = app.activeOnlineAccount();
    const int userAvatarHandle = (activeAcc.loggedIn && !activeAcc.avatarUrl.empty())
        ? app.lookupOrRequestCover(activeAcc.avatarUrl)
        : 0;

    nvgIntersectScissor(vg, 24.0f, 68.0f, w - 48.0f, h - 166.0f);

    const int startIdx = std::max(0, q.activeIndex - 3);
    const float rowStride = 114.0f;
    const float activeBaseY = h * 0.66f;
    const float slideEase = easeOutCubic(lineEnterTimer_ / 0.34f);
    const float bounceEase = easeOutBack(std::min(1.0f, lineEnterTimer_ / 0.36f));
    const float vocalBounce = std::clamp(smoothMid_ * 0.7f + smoothBeat_ * 0.55f, 0.0f, 1.0f);

    for (int idx = startIdx; idx <= q.activeIndex; ++idx) {
        const auto& ln = doc.lines[static_cast<std::size_t>(idx)];
        const auto* para = songProgram_.spanForLine(idx);
        const bool isActive = (idx == q.activeIndex);
        const bool isRight = ln.isDuetRight ? true : ((idx % 2) == 1);
        const int personaIdx = ln.isDuetRight
            ? 1
            : ((para ? (para->startLine + (isRight ? 1 : 0)) : idx) % 4);
        const int age = q.activeIndex - idx;
        const float y = activeBaseY - (static_cast<float>(age) - (1.0f - slideEase)) * rowStride;
        const float rowAlpha = isActive ? slideEase : std::clamp(0.92f - static_cast<float>(age) * 0.18f, 0.28f, 0.92f);

        std::string displayText = ln.text;
        bool stillTyping = false;
        if (isActive) {
            const double lineEnd = resolveLineEndSec(doc, idx);
            const double dur = std::max(0.35, (lineEnd - ln.startSec) * 0.72);
            const float prog = static_cast<float>(std::clamp((curSec - ln.startSec) / dur, 0.08, 1.0));
            auto chars = splitUtf8Chars(ln.text);
            const std::size_t vis = std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(static_cast<float>(chars.size()) * prog)));
            stillTyping = (vis < chars.size());
            displayText.clear();
            for (std::size_t k = 0; k < std::min(vis, chars.size()); ++k) displayText += chars[k];
        }

        const float fontPx = isActive ? 25.0f : 22.0f;
        setFontSafe(vg, "sans");
        nvgFontSize(vg, fontPx);
        const float textW = std::min(w * 0.54f, nvgTextBounds(vg, 0.0f, 0.0f, displayText.c_str(), nullptr, nullptr));
        const bool hasTrans = !ln.translation.empty();
        float transW = 0.0f;
        if (hasTrans) {
            nvgFontSize(vg, 14.5f);
            transW = std::min(w * 0.54f, nvgTextBounds(vg, 0.0f, 0.0f, truncateUtf8(ln.translation, 34).c_str(), nullptr, nullptr));
        }
        const float bubbleW = std::max(126.0f, std::max(textW, transW) + (stillTyping ? 66.0f : 52.0f));
        const float bubbleH = hasTrans ? 76.0f : 58.0f;
        const float avatarR = 24.0f;
        const float marginX = 54.0f;

        const float avatarCx = isRight ? (w - marginX - avatarR) : (marginX + avatarR);
        const float bubbleX = isRight ? (avatarCx - avatarR - 16.0f - bubbleW) : (avatarCx + avatarR + 16.0f);
        const float bubbleY = y - bubbleH * 0.5f;

        nvgSave(vg);
        nvgGlobalAlpha(vg, std::clamp(rowAlpha * stageLayerAlpha_, 0.0f, 1.0f));

        if (isActive) {
            const float popSc = 0.94f + 0.06f * bounceEase + vocalBounce * 0.018f;
            const float pivX = isRight ? (bubbleX + bubbleW) : bubbleX;
            const float pivY = bubbleY + bubbleH * 0.5f;
            nvgTranslate(vg, pivX, pivY);
            nvgScale(vg, popSc, popSc);
            nvgTranslate(vg, -pivX, -pivY);
        }

        if (isActive || ui.isDaylight) {
            NVGpaint bgGlow = isActive
                ? nvgBoxGradient(
                    vg, bubbleX, bubbleY + (ui.isDaylight ? 4.0f : 0.0f), bubbleW, bubbleH, bubbleH * 0.5f, 22.0f,
                    nvgRGBAf(bubbleSky.r, bubbleSky.g, bubbleSky.b, ui.isDaylight ? 0.28f : 0.36f),
                    nvgRGBAf(bubbleSky.r, bubbleSky.g, bubbleSky.b, 0.0f))
                : nvgBoxGradient(
                    vg, bubbleX, bubbleY + 3.0f, bubbleW, bubbleH, bubbleH * 0.5f, 16.0f,
                    nvgRGBA(15, 23, 42, 24), nvgRGBA(15, 23, 42, 0));
            nvgBeginPath(vg);
            nvgRect(vg, bubbleX - 24.0f, bubbleY - 24.0f, bubbleW + 48.0f, bubbleH + 48.0f);
            nvgFillPaint(vg, bgGlow);
            nvgFill(vg);
        }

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

        const NVGcolor inkCol = ui.isDaylight
            ? (isActive ? nvgRGBA(255, 255, 255, 250) : ui.textPrimary)
            : (isRight ? nvgRGBA(16, 24, 38, 242) : nvgRGBA(246, 250, 255, 245));
        setFontSafe(vg, "sans");
        nvgFontSize(vg, fontPx);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, inkCol);
        const float textY = hasTrans ? (bubbleY + 28.0f) : (bubbleY + bubbleH * 0.5f);
        nvgText(vg, bubbleX + 26.0f, textY, truncateUtf8(displayText, 28).c_str(), nullptr);

        if (isActive && stillTyping) {
            const float dotAlpha = 0.45f + 0.50f * (0.5f + 0.5f * std::sin(timeSec * 10.0f));
            nvgBeginPath(vg);
            nvgCircle(vg, bubbleX + 34.0f + textW, textY, 3.6f);
            nvgFillColor(vg, nvgRGBAf(inkCol.r, inkCol.g, inkCol.b, dotAlpha));
            nvgFill(vg);
        }

        if (hasTrans) {
            nvgFontSize(vg, 14.5f);
            nvgFillColor(vg, nvgRGBAf(inkCol.r, inkCol.g, inkCol.b, 0.78f));
            nvgText(vg, bubbleX + 26.0f, bubbleY + 54.0f, truncateUtf8(ln.translation, 34).c_str(), nullptr);
        }

        const bool showSticker = (para && para->isChorus && (idx % 2 == 0)) ||
                                 (ln.text.find('!') != std::string::npos) ||
                                 (ln.text.find("！") != std::string::npos) ||
                                 (isActive && smoothDownbeat_ > 0.35f);
        if (showSticker) {
            const int stickerKind = (idx + personaIdx) % 3;
            const float stX = isRight ? (bubbleX - 6.0f) : (bubbleX + bubbleW + 6.0f);
            const float stY = bubbleY + 4.0f;
            const float stScale = isActive ? (0.85f + 0.20f * bounceEase + vocalBounce * 0.12f) : 0.82f;
            drawCappellaSticker(vg, stX, stY, stickerKind, stScale, foliaGold(pal, 1.0f));
        }

        nvgFontSize(vg, 13.0f);
        nvgTextAlign(vg, isRight ? (NVG_ALIGN_RIGHT | NVG_ALIGN_BOTTOM) : (NVG_ALIGN_LEFT | NVG_ALIGN_BOTTOM));
        nvgFillColor(vg, withAlpha(ui.textSecondary, 0.80f));
        nvgText(vg, isRight ? (bubbleX - 12.0f) : (bubbleX + bubbleW + 12.0f), bubbleY + bubbleH - 4.0f,
                fmtShortTime(ln.startSec).c_str(), nullptr);

        const float avCy = bubbleY + bubbleH - avatarR;
        if (isActive) {
            nvgBeginPath(vg);
            nvgCircle(vg, avatarCx, avCy, avatarR + 4.0f + vocalBounce * 4.5f);
            nvgStrokeColor(vg, nvgRGBAf(bubbleSky.r, bubbleSky.g, bubbleSky.b, 0.45f + vocalBounce * 0.35f));
            nvgStrokeWidth(vg, 1.6f);
            nvgStroke(vg);
        }

        if (isRight && userAvatarHandle > 0) {
            nvgBeginPath(vg);
            nvgCircle(vg, avatarCx, avCy, avatarR);
            nvgFillPaint(vg, nvgImagePattern(
                vg, avatarCx - avatarR, avCy - avatarR,
                avatarR * 2.0f, avatarR * 2.0f, 0.0f, userAvatarHandle, 1.0f));
            nvgFill(vg);
        } else {
            drawCappellaVectorAvatar(vg, avatarCx, avCy, avatarR, personaIdx, isActive, vocalBounce);
        }

        nvgBeginPath(vg);
        nvgCircle(vg, avatarCx, avCy, avatarR);
        nvgStrokeColor(vg, ui.isDaylight ? ui.avatarRing : nvgRGBA(255, 255, 255, 72));
        nvgStrokeWidth(vg, ui.isDaylight ? 1.8f : 1.3f);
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
