#include "folia/app/lyric_stage_view.hpp"
#include "folia/app/ui_theme.hpp"
#include "folia/app/vector_icons.hpp"

#include <algorithm>
#include <array>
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

NVGcolor rgbHex(std::uint32_t hex, float a = 1.0f) {
    const float r = static_cast<float>((hex >> 16) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((hex >> 8) & 0xFFu) / 255.0f;
    const float b = static_cast<float>(hex & 0xFFu) / 255.0f;
    return nvgRGBAf(r, g, b, std::clamp(a, 0.0f, 1.0f));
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

float smoothstep01(float edge0, float edge1, float x) {
    if (std::abs(edge1 - edge0) < 1e-6f) return (x >= edge1) ? 1.0f : 0.0f;
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Upstream hanabi/timeline.ts easeSeptic: zero velocity & acceleration at both ends
float easeSeptic(float p) {
    const float t = std::clamp(p, 0.0f, 1.0f);
    const float t2 = t * t;
    const float t3 = t2 * t;
    const float t4 = t2 * t2;
    return t4 * (35.0f - 84.0f * t + 70.0f * t2 - 20.0f * t3);
}

// Upstream hanabi/hanabiTransitions.ts launch(p): accelerates from rest to constant speed 2 at p=1
float hanabiLaunchCurve(float p) {
    if (p <= 0.0f) return 0.0f;
    if (p >= 1.0f) return 1.0f + 2.0f * (p - 1.0f);
    return p * p * p * (2.0f - p);
}

float easeOutBack(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float c1 = 1.70158f;
    const float c3 = c1 + 1.0f;
    const float u = t - 1.0f;
    return 1.0f + c3 * u * u * u + c1 * u * u;
}

float easeOutCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float u = 1.0f - t;
    return 1.0f - u * u * u;
}

std::string truncateUtf8(const std::string& s, std::size_t maxChars) {
    const auto cps = splitUtf8Codepoints(s);
    if (cps.size() <= maxChars) return s;
    std::string out;
    for (std::size_t i = 0; i < maxChars; ++i) out += cps[i];
    out += "...";
    return out;
}

std::string toUpperAscii(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }
    return out;
}

std::string fmtTimeCode(double sec) {
    const int s = static_cast<int>(std::max(0.0, sec));
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", s / 60, s % 60);
    return buf;
}

double resolveLineEndSec(const LyricDocument& doc, int idx) {
    if (idx < 0 || idx >= static_cast<int>(doc.lines.size())) return 0.0;
    const auto& line = doc.lines[static_cast<std::size_t>(idx)];
    if (line.endSec > line.startSec + 0.15) return line.endSec;
    if (idx + 1 < static_cast<int>(doc.lines.size()) &&
        doc.lines[static_cast<std::size_t>(idx + 1)].startSec > line.startSec + 0.15) {
        return std::min(line.startSec + 9.0, doc.lines[static_cast<std::size_t>(idx + 1)].startSec);
    }
    return line.startSec + 4.5;
}

// Wraps a UTF-8 string into up to maxLines lines that fit within maxWidth px
std::vector<std::string> wrapTextLines(NVGcontext* vg, const std::string& text, float maxWidth, int maxLines) {
    std::vector<std::string> out;
    if (text.empty() || maxLines <= 0) return out;
    const float fullW = nvgTextBounds(vg, 0.0f, 0.0f, text.c_str(), nullptr, nullptr);
    if (fullW <= maxWidth || maxLines == 1) {
        out.push_back(text);
        return out;
    }
    const auto cps = splitUtf8Codepoints(text);
    std::string current;
    for (std::size_t i = 0; i < cps.size(); ++i) {
        const std::string cand = current + cps[i];
        const float cw = nvgTextBounds(vg, 0.0f, 0.0f, cand.c_str(), nullptr, nullptr);
        if (cw > maxWidth && !current.empty()) {
            out.push_back(current);
            if (static_cast<int>(out.size()) >= maxLines - 1) {
                // Remaining text goes into final line (trimmed if too long)
                std::string rest;
                for (std::size_t j = i; j < cps.size(); ++j) {
                    const std::string test = rest + cps[j];
                    if (nvgTextBounds(vg, 0.0f, 0.0f, (test + "...").c_str(), nullptr, nullptr) > maxWidth && !rest.empty()) {
                        rest += "...";
                        break;
                    }
                    rest = test;
                }
                out.push_back(rest);
                return out;
            }
            current = (cps[i] == " ") ? std::string() : cps[i];
        } else {
            current = cand;
        }
    }
    if (!current.empty()) out.push_back(current);
    return out;
}

// ============================================================================
// Hanabi Vector Primitives (Direct port of collagePainters.ts + fireworks.ts)
// ============================================================================

constexpr std::array<std::uint32_t, 6> kHanabiCandyHex = {
    0xFF7EB6u, // Bubblegum pink
    0xFFD166u, // Sunshine gold
    0x72EFDDu, // Mint aqua
    0xB8A9FFu, // Lavender
    0xFF9F68u, // Peach coral
    0x64DFDFu, // Sky turquoise
};

NVGcolor hanabiCandyColor(int idx, const ThemePalette& pal, float alpha = 1.0f) {
    const NVGcolor c = rgbHex(kHanabiCandyHex[static_cast<std::size_t>(idx) % kHanabiCandyHex.size()], alpha);
    const NVGcolor tint = toNvg(pal.accent, alpha);
    return mixNvg(c, tint, pal.isDaylight ? 0.16f : 0.22f);
}

void buildStickerPath(NVGcontext* vg, int shapeKind, float r) {
    const int k = shapeKind % 7;
    if (k == 0) {
        // Heart
        nvgMoveTo(vg, 0.0f, r * 0.85f);
        nvgBezierTo(vg, -r * 1.25f, r * 0.05f, -r * 0.95f, -r * 0.95f, 0.0f, -r * 0.42f);
        nvgBezierTo(vg, r * 0.95f, -r * 0.95f, r * 1.25f, r * 0.05f, 0.0f, r * 0.85f);
        nvgClosePath(vg);
    } else if (k == 1) {
        // 5-point Star
        for (int i = 0; i < 10; ++i) {
            const float rad = (i % 2 == 0) ? r : r * 0.48f;
            const float ang = -kPi * 0.5f + static_cast<float>(i) * (kPi / 5.0f);
            const float px = std::cos(ang) * rad;
            const float py = std::sin(ang) * rad;
            if (i == 0) nvgMoveTo(vg, px, py);
            else nvgLineTo(vg, px, py);
        }
        nvgClosePath(vg);
    } else if (k == 2) {
        // 4-point Sparkle
        const float pinch = r * 0.18f;
        nvgMoveTo(vg, 0.0f, -r);
        nvgQuadTo(vg, pinch, -pinch, r, 0.0f);
        nvgQuadTo(vg, pinch, pinch, 0.0f, r);
        nvgQuadTo(vg, -pinch, pinch, -r, 0.0f);
        nvgQuadTo(vg, -pinch, -pinch, 0.0f, -r);
        nvgClosePath(vg);
    } else if (k == 3) {
        // 5-petal Flower
        for (int i = 0; i < 5; ++i) {
            const float ang = -kPi * 0.5f + static_cast<float>(i) * (kTwoPi / 5.0f);
            nvgCircle(vg, std::cos(ang) * r * 0.52f, std::sin(ang) * r * 0.52f, r * 0.42f);
        }
        nvgCircle(vg, 0.0f, 0.0f, r * 0.34f);
    } else if (k == 4) {
        // Fluffy Cloud
        nvgCircle(vg, -r * 0.46f, r * 0.14f, r * 0.36f);
        nvgCircle(vg, -r * 0.10f, -r * 0.16f, r * 0.46f);
        nvgCircle(vg, r * 0.36f, -r * 0.02f, r * 0.40f);
        nvgCircle(vg, r * 0.58f, r * 0.22f, r * 0.27f);
        nvgCircle(vg, r * 0.06f, r * 0.26f, r * 0.38f);
    } else if (k == 5) {
        // Ribbon Bow
        nvgMoveTo(vg, 0.0f, 0.0f);
        nvgBezierTo(vg, -r * 0.5f, -r * 0.74f, -r * 1.05f, -r * 0.54f, -r * 0.94f, 0.0f);
        nvgBezierTo(vg, -r * 1.05f, r * 0.54f, -r * 0.5f, r * 0.74f, 0.0f, 0.0f);
        nvgBezierTo(vg, r * 0.5f, -r * 0.74f, r * 1.05f, -r * 0.54f, r * 0.94f, 0.0f);
        nvgBezierTo(vg, r * 1.05f, r * 0.54f, r * 0.5f, r * 0.74f, 0.0f, 0.0f);
        nvgCircle(vg, 0.0f, 0.0f, r * 0.25f);
    } else {
        // Cute Cat Silhouette
        nvgCircle(vg, 0.0f, r * 0.12f, r * 0.74f);
        nvgMoveTo(vg, -r * 0.68f, -r * 0.16f);
        nvgLineTo(vg, -r * 0.58f, -r * 0.92f);
        nvgLineTo(vg, -r * 0.10f, -r * 0.56f);
        nvgClosePath(vg);
        nvgMoveTo(vg, r * 0.68f, -r * 0.16f);
        nvgLineTo(vg, r * 0.58f, -r * 0.92f);
        nvgLineTo(vg, r * 0.10f, -r * 0.56f);
        nvgClosePath(vg);
    }
}

void drawDieCutSticker(NVGcontext* vg, float x, float y, float radius, float rot, int shapeKind, NVGcolor fillCol, float alpha) {
    if (alpha <= 0.02f) return;
    nvgSave(vg);
    nvgTranslate(vg, x, y);
    nvgRotate(vg, rot);
    nvgLineJoin(vg, NVG_ROUND);
    nvgLineCap(vg, NVG_ROUND);

    const float borderW = std::max(4.0f, radius * 0.36f);

    // 1) Drop shadow offset down-right
    nvgSave(vg);
    nvgTranslate(vg, radius * 0.12f, radius * 0.17f);
    nvgBeginPath(vg);
    buildStickerPath(vg, shapeKind, radius);
    nvgStrokeColor(vg, nvgRGBA(30, 16, 48, static_cast<int>(74.0f * alpha)));
    nvgFillColor(vg, nvgRGBA(30, 16, 48, static_cast<int>(74.0f * alpha)));
    nvgStrokeWidth(vg, borderW);
    nvgStroke(vg);
    nvgFill(vg);
    nvgRestore(vg);

    // 2) Crisp white die-cut border
    nvgBeginPath(vg);
    buildStickerPath(vg, shapeKind, radius);
    nvgStrokeColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(246.0f * alpha)));
    nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(246.0f * alpha)));
    nvgStrokeWidth(vg, borderW);
    nvgStroke(vg);
    nvgFill(vg);

    // 3) Vivid candy body
    nvgBeginPath(vg);
    buildStickerPath(vg, shapeKind, radius);
    nvgFillColor(vg, withAlpha(fillCol, 0.96f * alpha));
    nvgFill(vg);

    // 4) Soft top-left gloss highlight
    nvgBeginPath(vg);
    nvgEllipse(vg, -radius * 0.24f, -radius * 0.24f, radius * 0.22f, radius * 0.12f);
    nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(105.0f * alpha)));
    nvgFill(vg);

    // 5) Cute facial details for cat sticker
    if ((shapeKind % 7) == 6) {
        const NVGcolor ink = nvgRGBA(43, 31, 61, static_cast<int>(235.0f * alpha));
        nvgBeginPath(vg);
        nvgCircle(vg, -radius * 0.28f, radius * 0.08f, radius * 0.08f);
        nvgCircle(vg, radius * 0.28f, radius * 0.08f, radius * 0.08f);
        nvgFillColor(vg, ink);
        nvgFill(vg);

        nvgBeginPath(vg);
        nvgEllipse(vg, -radius * 0.44f, radius * 0.26f, radius * 0.12f, radius * 0.07f);
        nvgEllipse(vg, radius * 0.44f, radius * 0.26f, radius * 0.12f, radius * 0.07f);
        nvgFillColor(vg, nvgRGBA(255, 120, 160, static_cast<int>(150.0f * alpha)));
        nvgFill(vg);

        nvgBeginPath(vg);
        nvgArc(vg, -radius * 0.09f, radius * 0.26f, radius * 0.09f, 0.15f, kPi - 0.15f, NVG_CW);
        nvgMoveTo(vg, 0.0f, radius * 0.26f);
        nvgArc(vg, radius * 0.09f, radius * 0.26f, radius * 0.09f, 0.15f, kPi - 0.15f, NVG_CW);
        nvgStrokeColor(vg, ink);
        nvgStrokeWidth(vg, std::max(1.2f, radius * 0.07f));
        nvgStroke(vg);
    }

    nvgRestore(vg);
}

void drawHanabiCollageStrip(
    NVGcontext* vg,
    float cx,
    float cy,
    float length,
    float thickness,
    float angleRad,
    int stripKind,
    int colorIdx,
    const ThemePalette& pal,
    float scrollPhase,
    float alpha) {
    if (alpha <= 0.02f) return;
    nvgSave(vg);
    nvgTranslate(vg, cx, cy);
    nvgRotate(vg, angleRad);

    const float halfL = length * 0.5f;
    const float halfT = thickness * 0.5f;
    const int kind = stripKind % 4;

    if (kind == 0) {
        // 35mm Film Strip with sprocket holes and pastel frame cells
        nvgBeginPath(vg);
        nvgRoundedRect(vg, -halfL, -halfT, length, thickness, 4.0f);
        nvgFillColor(vg, nvgRGBA(43, 31, 61, static_cast<int>(218.0f * alpha)));
        nvgFill(vg);

        const float frameW = thickness * 1.18f;
        const int frames = std::max(3, static_cast<int>(length / frameW));
        const float startX = -static_cast<float>(frames) * frameW * 0.5f;
        const float holeW = frameW * 0.13f;
        const float holeH = thickness * 0.12f;

        for (int f = 0; f < frames; ++f) {
            const float fx = startX + static_cast<float>(f) * frameW;
            // Sprocket holes top & bottom
            for (int h = 0; h < 4; ++h) {
                const float hx = fx + (static_cast<float>(h) + 0.5f) * (frameW * 0.25f) - holeW * 0.5f;
                nvgBeginPath(vg);
                nvgRoundedRect(vg, hx, -halfT + thickness * 0.07f, holeW, holeH, 1.5f);
                nvgRoundedRect(vg, hx, halfT - thickness * 0.07f - holeH, holeW, holeH, 1.5f);
                nvgFillColor(vg, nvgRGBA(248, 245, 255, static_cast<int>(190.0f * alpha)));
                nvgFill(vg);
            }
            // Pastel picture frame
            const float cellX = fx + frameW * 0.08f;
            const float cellW = frameW * 0.84f;
            const float cellH = thickness * 0.50f;
            nvgBeginPath(vg);
            nvgRoundedRect(vg, cellX, -cellH * 0.5f, cellW, cellH, 4.0f);
            nvgFillColor(vg, hanabiCandyColor(colorIdx + f * 2, pal, 0.88f * alpha));
            nvgFill(vg);

            // White mini emblem centered in cell
            nvgSave(vg);
            nvgTranslate(vg, cellX + cellW * 0.5f, 0.0f);
            nvgBeginPath(vg);
            buildStickerPath(vg, f % 3, cellH * 0.26f);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(215.0f * alpha)));
            nvgFill(vg);
            nvgRestore(vg);
        }
    } else if (kind == 1) {
        // Scalloped Lace Trim + Candy Satin Ribbon
        const float scallopR = std::max(5.0f, thickness * 0.22f);
        const float bodyH = thickness * 0.48f;
        const int scallops = std::max(4, static_cast<int>(length / (scallopR * 2.0f)));
        const float startX = -static_cast<float>(scallops) * scallopR;

        // Soft drop shadow
        nvgBeginPath(vg);
        nvgRect(vg, -halfL, -bodyH * 0.5f + 3.0f, length, bodyH);
        nvgFillColor(vg, nvgRGBA(30, 16, 48, static_cast<int>(52.0f * alpha)));
        nvgFill(vg);

        // White lace body + scalloped edges
        nvgBeginPath(vg);
        nvgRect(vg, -halfL, -bodyH * 0.5f, length, bodyH);
        for (int s = 0; s < scallops; ++s) {
            const float sx = startX + (static_cast<float>(s) + 0.5f) * (scallopR * 2.0f);
            nvgCircle(vg, sx, -bodyH * 0.5f, scallopR);
            nvgCircle(vg, sx, bodyH * 0.5f, scallopR);
        }
        nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(232.0f * alpha)));
        nvgFill(vg);

        // Tiny dark eyelet dots
        nvgBeginPath(vg);
        for (int s = 0; s < scallops; ++s) {
            const float sx = startX + (static_cast<float>(s) + 0.5f) * (scallopR * 2.0f);
            nvgCircle(vg, sx, -bodyH * 0.5f - scallopR * 0.35f, scallopR * 0.22f);
            nvgCircle(vg, sx, bodyH * 0.5f + scallopR * 0.35f, scallopR * 0.22f);
        }
        nvgFillColor(vg, nvgRGBA(30, 16, 48, static_cast<int>(92.0f * alpha)));
        nvgFill(vg);

        // Center satin candy ribbon + highlight thread
        const float ribH = thickness * 0.22f;
        nvgBeginPath(vg);
        nvgRect(vg, -halfL, -ribH * 0.5f, length, ribH);
        nvgFillColor(vg, hanabiCandyColor(colorIdx, pal, 0.92f * alpha));
        nvgFill(vg);

        nvgBeginPath(vg);
        nvgRect(vg, -halfL, -ribH * 0.28f, length, std::max(1.2f, ribH * 0.18f));
        nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(125.0f * alpha)));
        nvgFill(vg);
    } else if (kind == 2) {
        // Dashed Scissor Cut Line + Traveling Vector Scissors
        const float dashPeriod = 22.0f;
        const float dashLen = 12.0f;
        nvgLineCap(vg, NVG_ROUND);
        for (float dx = -halfL; dx < halfL; dx += dashPeriod) {
            const float x1 = std::min(halfL, dx + dashLen);
            nvgBeginPath(vg);
            nvgMoveTo(vg, dx, 2.0f);
            nvgLineTo(vg, x1, 2.0f);
            nvgStrokeColor(vg, nvgRGBA(30, 16, 48, static_cast<int>(90.0f * alpha)));
            nvgStrokeWidth(vg, 3.0f);
            nvgStroke(vg);

            nvgBeginPath(vg);
            nvgMoveTo(vg, dx, 0.0f);
            nvgLineTo(vg, x1, 0.0f);
            nvgStrokeColor(vg, hanabiCandyColor(colorIdx, pal, 0.92f * alpha));
            nvgStrokeWidth(vg, 2.6f);
            nvgStroke(vg);
        }

        // Stylized scissors sliding along the dashed trail
        const float scX = -halfL + std::fmod(scrollPhase * 95.0f, length);
        const float snip = std::sin(scrollPhase * 9.0f) * 0.16f;
        nvgSave(vg);
        nvgTranslate(vg, scX, 0.0f);
        const NVGcolor ink = nvgRGBA(43, 31, 61, static_cast<int>(235.0f * alpha));
        for (int dir : {-1, 1}) {
            nvgSave(vg);
            nvgRotate(vg, static_cast<float>(dir) * (0.18f + snip));
            nvgBeginPath(vg);
            nvgMoveTo(vg, -4.0f, 0.0f);
            nvgLineTo(vg, 18.0f, -static_cast<float>(dir) * 3.0f);
            nvgLineTo(vg, -4.0f, static_cast<float>(dir) * 4.5f);
            nvgClosePath(vg);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(240.0f * alpha)));
            nvgFill(vg);
            nvgStrokeColor(vg, ink);
            nvgStrokeWidth(vg, 1.8f);
            nvgStroke(vg);
            nvgRestore(vg);

            nvgBeginPath(vg);
            nvgCircle(vg, -11.0f, static_cast<float>(dir) * 7.5f, 5.5f);
            nvgStrokeColor(vg, ink);
            nvgStrokeWidth(vg, 3.6f);
            nvgStroke(vg);
            nvgStrokeColor(vg, hanabiCandyColor(0, pal, 0.95f * alpha));
            nvgStrokeWidth(vg, 2.0f);
            nvgStroke(vg);
        }
        nvgBeginPath(vg);
        nvgCircle(vg, -1.0f, 0.0f, 2.0f);
        nvgFillColor(vg, ink);
        nvgFill(vg);
        nvgRestore(vg);
    } else {
        // Semi-transparent Sawtooth Washi Tape with Diagonal Stripes
        const float tapeL = std::min(length, 210.0f);
        const float tapeHalf = tapeL * 0.5f;
        const float tooth = 6.0f;
        nvgBeginPath(vg);
        nvgMoveTo(vg, -tapeHalf, -halfT);
        for (float yy = -halfT; yy <= halfT; yy += tooth) {
            const bool odd = (static_cast<int>((yy + halfT) / tooth) & 1) != 0;
            nvgLineTo(vg, -tapeHalf + (odd ? 4.5f : 0.0f), yy);
        }
        nvgLineTo(vg, tapeHalf, halfT);
        for (float yy = halfT; yy >= -halfT; yy -= tooth) {
            const bool odd = (static_cast<int>((yy + halfT) / tooth) & 1) != 0;
            nvgLineTo(vg, tapeHalf - (odd ? 4.5f : 0.0f), yy);
        }
        nvgClosePath(vg);
        nvgFillColor(vg, hanabiCandyColor(colorIdx, pal, 0.68f * alpha));
        nvgFill(vg);

        // White diagonal stripes clipped gently inside tape bounds
        nvgBeginPath(vg);
        for (float sx = -tapeHalf + 12.0f; sx < tapeHalf - 12.0f; sx += 18.0f) {
            nvgMoveTo(vg, sx - 6.0f, halfT - 2.0f);
            nvgLineTo(vg, sx + 10.0f, -halfT + 2.0f);
        }
        nvgStrokeColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(130.0f * alpha)));
        nvgStrokeWidth(vg, 4.2f);
        nvgStroke(vg);
    }

    nvgRestore(vg);
}

// Closed-form ballistic firework launch + chrysanthemum/willow burst
void drawHanabiFirework(
    NVGcontext* vg,
    float bx,
    float by,
    float radiusScale,
    float ageSec,
    std::uint32_t seed,
    int colorIdx,
    bool isChorus,
    const ThemePalette& pal,
    float layerAlpha,
    std::vector<StageBloomEmitter>& bloomEmitters,
    float w,
    float h) {
    // Launch rocket trail occupies [-0.42s .. 0.0s] before detonation at ageSec == 0
    if (ageSec < 0.0f) {
        if (ageSec < -0.44f) return;
        const float lt = std::clamp((ageSec + 0.44f) / 0.44f, 0.0f, 1.0f);
        const float ease = 1.0f - (1.0f - lt) * (1.0f - lt);
        const float startY = std::min(h + 30.0f, by + 280.0f);
        const float curY = startY + (by - startY) * ease;
        const float driftX = std::sin(lt * kPi) * (hashUnitFloat(seed, 11) - 0.5f) * 34.0f;
        const float curX = bx + driftX;

        const NVGcolor c = hanabiCandyColor(colorIdx, pal, 0.92f * layerAlpha);
        nvgBeginPath(vg);
        nvgMoveTo(vg, curX, curY);
        nvgLineTo(vg, bx + driftX * 0.55f, curY + 42.0f * (1.0f - lt * 0.45f));
        nvgStrokeColor(vg, withAlpha(c, 0.55f * (1.0f - lt * 0.25f) * layerAlpha));
        nvgStrokeWidth(vg, 2.4f);
        nvgStroke(vg);

        nvgBeginPath(vg);
        nvgCircle(vg, curX, curY, 3.6f);
        nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(240.0f * layerAlpha)));
        nvgFill(vg);
        return;
    }

    const float duration = isChorus ? 1.85f : 1.55f;
    if (ageSec > duration) return;

    const float t = ageSec / duration;
    const float fade = (1.0f - smoothstep01(0.45f, 1.0f, t)) * layerAlpha;
    if (fade <= 0.01f) return;

    const NVGcolor primaryCol = hanabiCandyColor(colorIdx, pal, 1.0f);
    const NVGcolor accentCol = hanabiCandyColor(colorIdx + 2, pal, 1.0f);

    // Detonation flash core (first 0.28s)
    if (ageSec < 0.28f) {
        const float ft = 1.0f - ageSec / 0.28f;
        const float coreR = (28.0f + 46.0f * (1.0f - ft)) * radiusScale;
        NVGpaint glow = nvgRadialGradient(
            vg, bx, by, 0.0f, coreR,
            nvgRGBA(255, 255, 255, static_cast<int>(215.0f * ft * ft * layerAlpha)),
            withAlpha(primaryCol, 0.0f));
        nvgBeginPath(vg);
        nvgCircle(vg, bx, by, coreR);
        nvgFillPaint(vg, glow);
        nvgFill(vg);
    }

    // Feed bright active bursts into Dual-Kawase HDR Bloom pyramid
    if (bloomEmitters.size() < static_cast<std::size_t>(StageGlEffects::kMaxBloomEmitters) && ageSec < 0.95f) {
        StageBloomEmitter em{};
        em.x = std::clamp(bx / std::max(1.0f, w), 0.02f, 0.98f);
        em.y = std::clamp(by / std::max(1.0f, h), 0.02f, 0.98f);
        const float spread = (0.055f + 0.085f * easeOutCubic(ageSec / 0.95f)) * radiusScale;
        em.rx = spread;
        em.ry = spread * (w / std::max(1.0f, h));
        em.r = primaryCol.r;
        em.g = primaryCol.g;
        em.b = primaryCol.b;
        em.intensity = (1.0f - ageSec / 0.95f) * (isChorus ? 1.05f : 0.72f);
        em.ringMode = (ageSec > 0.16f) ? 1.0f : 0.0f;
        em.softness = 0.60f;
        bloomEmitters.push_back(em);
    }

    // Ballistic star petals with air-drag + gravity droop
    const int rays = isChorus ? 28 : 20;
    const float maxR = (108.0f + hashUnitFloat(seed, 3) * 58.0f) * radiusScale;
    const float drag = 1.0f - std::exp(-ageSec * 3.2f);
    const float tailDrag = 1.0f - std::exp(-std::max(0.0f, ageSec - 0.11f) * 3.2f);
    const float gravity = 58.0f * ageSec * ageSec;
    const float tailGravity = 58.0f * std::max(0.0f, ageSec - 0.11f) * std::max(0.0f, ageSec - 0.11f);
    const float rotOff = hashUnitFloat(seed, 5) * kTwoPi;

    nvgLineCap(vg, NVG_ROUND);
    for (int i = 0; i < rays; ++i) {
        const float ang = rotOff + (static_cast<float>(i) / static_cast<float>(rays)) * kTwoPi
                        + (hashUnitFloat(seed, 30 + i) - 0.5f) * 0.12f;
        const float speedMul = 0.72f + hashUnitFloat(seed, 80 + i) * 0.42f;
        const float headR = maxR * speedMul * drag;
        const float tailR = maxR * speedMul * tailDrag;

        const float hx = bx + std::cos(ang) * headR;
        const float hy = by + std::sin(ang) * headR + gravity * 0.75f;
        const float tx = bx + std::cos(ang) * tailR;
        const float ty = by + std::sin(ang) * tailR + tailGravity * 0.75f;

        const float twinkle = 0.72f + 0.28f * std::sin(ageSec * 26.0f + static_cast<float>(i) * 1.9f);
        const NVGcolor sparkCol = ((i & 1) == 0) ? primaryCol : accentCol;

        // Luminous velocity streak
        nvgBeginPath(vg);
        nvgMoveTo(vg, tx, ty);
        nvgLineTo(vg, hx, hy);
        nvgStrokeColor(vg, withAlpha(sparkCol, 0.78f * fade * twinkle));
        nvgStrokeWidth(vg, (isChorus ? 2.8f : 2.2f) * (1.0f - t * 0.45f));
        nvgStroke(vg);

        // Star4 sparkle tip on alternate rays, crisp white pearl dot on others
        if ((i % 3) == 0 && t > 0.15f) {
            const float sr = (4.8f + 2.4f * twinkle) * (1.0f - t * 0.4f);
            nvgSave(vg);
            nvgTranslate(vg, hx, hy);
            nvgBeginPath(vg);
            buildStickerPath(vg, 2, sr);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(235.0f * fade * twinkle)));
            nvgFill(vg);
            nvgRestore(vg);
        } else {
            nvgBeginPath(vg);
            nvgCircle(vg, hx, hy, 2.2f * (1.0f - t * 0.35f));
            nvgFillColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(220.0f * fade * twinkle)));
            nvgFill(vg);
        }
    }

    // Inner pistil ring for chorus bursts
    if (isChorus && ageSec < 1.15f) {
        const float innerFade = (1.0f - ageSec / 1.15f) * layerAlpha;
        const float innerR = maxR * 0.48f * (1.0f - std::exp(-ageSec * 4.2f));
        for (int i = 0; i < 12; ++i) {
            const float ang = rotOff + 0.25f + (static_cast<float>(i) / 12.0f) * kTwoPi;
            const float px = bx + std::cos(ang) * innerR;
            const float py = by + std::sin(ang) * innerR + gravity * 0.45f;
            nvgBeginPath(vg);
            nvgCircle(vg, px, py, 2.6f);
            nvgFillColor(vg, withAlpha(accentCol, 0.88f * innerFade));
            nvgFill(vg);
        }
    }
}

// ============================================================================
// Metaphor Palette & Scientific Lineart Diagrams (metaphorPalette.ts + metaphorFigures.ts)
// ============================================================================

struct MetaphorColorSet {
    RgbColor paper;
    RgbColor ink;
    RgbColor accent;
    RgbColor tone;
};

float rgbLuma(const RgbColor& c) {
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

float rgbDist(const RgbColor& a, const RgbColor& b) {
    const float dr = a.r - b.r;
    const float dg = a.g - b.g;
    const float db = a.b - b.b;
    return std::sqrt(dr * dr + dg * dg + db * db);
}

RgbColor mixRgb(const RgbColor& a, const RgbColor& b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

RgbColor pullAwayFromPaper(const RgbColor& col, const RgbColor& paper, const RgbColor& ink, float minDist) {
    RgbColor out = col;
    for (float amt = 0.2f; rgbDist(out, paper) < minDist && amt <= 0.72f; amt += 0.1f) {
        out = mixRgb(col, ink, amt);
    }
    return out;
}

MetaphorColorSet resolveMetaphorColors(const ThemePalette& pal) {
    MetaphorColorSet out{};
    out.paper = pal.isDaylight
        ? mixRgb(pal.backdrop, {0.95f, 0.93f, 0.89f}, 0.42f)
        : mixRgb(pal.backdrop, {0.06f, 0.065f, 0.08f}, 0.35f);
    out.ink = pal.textPrimary;
    if (std::abs(rgbLuma(out.ink) - rgbLuma(out.paper)) < 0.22f) {
        out.ink = (rgbLuma(out.paper) > 0.5f) ? RgbColor{0.08f, 0.085f, 0.10f} : RgbColor{0.95f, 0.94f, 0.90f};
    }
    out.tone = pullAwayFromPaper(pal.textSecondary, out.paper, out.ink, 0.24f);
    out.accent = pullAwayFromPaper(pal.accent, out.paper, out.ink, 0.28f);
    if (rgbDist(out.accent, out.ink) < 0.26f) {
        out.accent = {0.88f, 0.30f, 0.22f}; // Classic printmaker vermilion accent
    }
    return out;
}

// Pen helper matching upstream metaphorFigures.ts (draws crisp scientific chalk/ink lineart with progressive reveal)
struct MetaphorPen {
    NVGcontext* vg = nullptr;
    float cx = 0.0f;
    float cy = 0.0f;
    float scale = 80.0f;
    float cosR = 1.0f;
    float sinR = 0.0f;
    float ageSec = 0.0f;
    float baseDelay = 0.0f;
    int strokeIdx = 0;
    NVGcolor strokeCol{};
    NVGcolor noteCol{};

    void toScreen(float x, float y, float& ox, float& oy) const {
        ox = cx + (x * cosR - y * sinR) * scale;
        oy = cy + (x * sinR + y * cosR) * scale;
    }

    float nextReveal() {
        const float born = baseDelay + static_cast<float>(strokeIdx / 3) * 0.11f;
        strokeIdx += 1;
        return smoothstep01(born, born + 0.18f, ageSec);
    }

    void line(float x0, float y0, float x1, float y1, int dashes = 0, float weight = 1.0f) {
        const float rev = nextReveal();
        if (rev <= 0.02f) return;
        float ax, ay, bx, by;
        toScreen(x0, y0, ax, ay);
        toScreen(x1, y1, bx, by);
        const float ex = ax + (bx - ax) * rev;
        const float ey = ay + (by - ay) * rev;

        nvgStrokeColor(vg, withAlpha(strokeCol, strokeCol.a * rev));
        nvgStrokeWidth(vg, std::max(1.0f, 1.35f * weight));
        if (dashes <= 1) {
            nvgBeginPath(vg);
            nvgMoveTo(vg, ax, ay);
            nvgLineTo(vg, ex, ey);
            nvgStroke(vg);
        } else {
            nvgBeginPath(vg);
            for (int d = 0; d < dashes; ++d) {
                const float t0 = static_cast<float>(d) / static_cast<float>(dashes);
                const float t1 = std::min(1.0f, t0 + 0.55f / static_cast<float>(dashes));
                if (t0 > rev) break;
                const float u1 = std::min(t1, rev);
                nvgMoveTo(vg, ax + (bx - ax) * t0, ay + (by - ay) * t0);
                nvgLineTo(vg, ax + (bx - ax) * u1, ay + (by - ay) * u1);
            }
            nvgStroke(vg);
        }
    }

    void arrow(float x0, float y0, float x1, float y1, float at = 0.55f) {
        line(x0, y0, x1, y1, 0, 1.0f);
        const float ang = std::atan2(y1 - y0, x1 - x0);
        const float hx = x0 + (x1 - x0) * at;
        const float hy = y0 + (y1 - y0) * at;
        line(hx, hy, hx - std::cos(ang + 0.45f) * 0.12f, hy - std::sin(ang + 0.45f) * 0.12f);
        line(hx, hy, hx - std::cos(ang - 0.45f) * 0.12f, hy - std::sin(ang - 0.45f) * 0.12f);
    }

    void wave(float x0, float y0, float x1, float y1, int halfWaves, float amp) {
        const float rev = nextReveal();
        if (rev <= 0.02f) return;
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float len = std::max(0.001f, std::hypot(dx, dy));
        const float nx = -dy / len;
        const float ny = dx / len;
        const int steps = std::max(16, halfWaves * 6);

        nvgBeginPath(vg);
        for (int s = 0; s <= steps; ++s) {
            const float u = (static_cast<float>(s) / static_cast<float>(steps)) * rev;
            const float off = std::sin(u * static_cast<float>(halfWaves) * kPi) * amp;
            float sx, sy;
            toScreen(x0 + dx * u + nx * off, y0 + dy * u + ny * off, sx, sy);
            if (s == 0) nvgMoveTo(vg, sx, sy);
            else nvgLineTo(vg, sx, sy);
        }
        nvgStrokeColor(vg, withAlpha(strokeCol, strokeCol.a * rev));
        nvgStrokeWidth(vg, 1.35f);
        nvgStroke(vg);
    }

    void arc(float x, float y, float radius, float mid = 0.0f, float half = kPi, float weight = 1.0f) {
        const float rev = nextReveal();
        if (rev <= 0.02f) return;
        const int steps = std::max(14, static_cast<int>(half * 14.0f));
        const float startA = mid - half;
        const float spanA = half * 2.0f * rev;
        nvgBeginPath(vg);
        for (int s = 0; s <= steps; ++s) {
            const float a = startA + (static_cast<float>(s) / static_cast<float>(steps)) * spanA;
            float sx, sy;
            toScreen(x + std::cos(a) * radius, y + std::sin(a) * radius, sx, sy);
            if (s == 0) nvgMoveTo(vg, sx, sy);
            else nvgLineTo(vg, sx, sy);
        }
        nvgStrokeColor(vg, withAlpha(strokeCol, strokeCol.a * rev));
        nvgStrokeWidth(vg, std::max(1.0f, 1.35f * weight));
        nvgStroke(vg);
    }

    void dot(float x, float y, float radius) {
        const float rev = nextReveal();
        if (rev <= 0.02f) return;
        float sx, sy;
        toScreen(x, y, sx, sy);
        nvgBeginPath(vg);
        nvgCircle(vg, sx, sy, std::max(2.0f, radius * scale * rev));
        nvgFillColor(vg, withAlpha(strokeCol, strokeCol.a * rev));
        nvgFill(vg);
    }

    void note(const char* text, float x, float y, float sizeRel = 0.16f, int align = NVG_ALIGN_LEFT) {
        const float rev = nextReveal();
        if (rev <= 0.02f) return;
        float sx, sy;
        toScreen(x, y, sx, sy);
        setFontSafe(vg, "sans");
        nvgFontSize(vg, std::clamp(sizeRel * scale, 10.5f, 16.0f));
        nvgTextAlign(vg, align | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, withAlpha(noteCol, noteCol.a * rev));
        nvgText(vg, sx, sy, text, nullptr);
    }
};

void drawMetaphorScientificFigure(
    NVGcontext* vg,
    int figKind,
    float cx,
    float cy,
    float scale,
    float rotRad,
    float ageSec,
    float timeSec,
    std::uint32_t seed,
    NVGcolor strokeCol,
    NVGcolor noteCol) {
    MetaphorPen pen{};
    pen.vg = vg;
    pen.cx = cx;
    pen.cy = cy;
    pen.scale = scale;
    pen.cosR = std::cos(rotRad);
    pen.sinR = std::sin(rotRad);
    pen.ageSec = ageSec;
    pen.baseDelay = 0.06f;
    pen.strokeCol = strokeCol;
    pen.noteCol = noteCol;

    const int k = figKind % 8;
    if (k == 0) {
        // 1. Planetary Orbit (Keplerian live-orbiting planets!)
        pen.dot(0.0f, 0.0f, 0.085f);
        for (int i = 0; i < 3; ++i) {
            const float rad = 0.34f + static_cast<float>(i) * 0.32f;
            pen.arc(0.0f, 0.0f, rad);
            const float speed = ((i % 2 == 0) ? 1.0f : -1.0f) * 0.24f / std::pow(rad, 1.5f);
            const float ang = hashUnitFloat(seed, 10 + i) * kTwoPi + timeSec * speed;
            pen.dot(std::cos(ang) * rad, std::sin(ang) * rad, 0.042f + static_cast<float>(i) * 0.006f);
        }
        const float axisA = 0.45f + hashUnitFloat(seed, 20) * 0.7f;
        pen.line(0.0f, 0.0f, std::cos(axisA), std::sin(axisA), 8);
        pen.arc(0.0f, 0.0f, 0.18f, axisA * 0.5f, axisA * 0.5f);
        pen.note((seed & 1u) ? "T^2 ~ a^3" : "a = 1.52 AU", std::cos(axisA) * 1.05f, std::sin(axisA) * 1.05f, 0.15f);
    } else if (k == 1) {
        // 2. Starmap Constellation + Graduated Arc
        constexpr std::array<std::pair<float, float>, 6> pts = {{
            {-0.76f, -0.22f}, {-0.40f, 0.28f}, {-0.08f, -0.05f},
            {0.26f, 0.44f}, {0.58f, 0.08f}, {0.78f, -0.36f}
        }};
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const float px = pts[i].first + (hashUnitFloat(seed, static_cast<int>(i) * 2) - 0.5f) * 0.14f;
            const float py = pts[i].second + (hashUnitFloat(seed, static_cast<int>(i) * 2 + 1) - 0.5f) * 0.14f;
            pen.dot(px, py, 0.035f + hashUnitFloat(seed, 30 + static_cast<int>(i)) * 0.03f);
            if (i > 0) {
                const float prevX = pts[i - 1].first + (hashUnitFloat(seed, static_cast<int>(i - 1) * 2) - 0.5f) * 0.14f;
                const float prevY = pts[i - 1].second + (hashUnitFloat(seed, static_cast<int>(i - 1) * 2 + 1) - 0.5f) * 0.14f;
                pen.line(prevX, prevY, px, py);
            }
            if (i == 1) pen.arc(px, py, 0.14f);
            if (i == 4) {
                pen.line(px - 0.22f, py, px - 0.09f, py);
                pen.line(px + 0.09f, py, px + 0.22f, py);
                pen.line(px, py - 0.22f, px, py - 0.09f);
                pen.line(px, py + 0.09f, px, py + 0.22f);
            }
        }
        pen.arc(0.0f, 0.0f, 1.02f, 1.45f, 0.48f);
        for (int tk = -2; tk <= 2; ++tk) {
            const float a = 1.45f + static_cast<float>(tk) * 0.22f;
            pen.line(std::cos(a) * 1.02f, std::sin(a) * 1.02f, std::cos(a) * 1.11f, std::sin(a) * 1.11f);
        }
        pen.note((seed & 1u) ? "RA 05h 35m" : "d = 4.2 ly", -0.88f, -0.92f, 0.14f);
    } else if (k == 2) {
        // 3. Feynman s-channel Annihilation Diagram
        pen.arrow(-0.95f, -0.58f, -0.34f, 0.0f);
        pen.arrow(-0.34f, 0.0f, -0.95f, 0.58f);
        pen.wave(-0.34f, 0.0f, 0.34f, 0.0f, 7, 0.07f);
        pen.arrow(0.34f, 0.0f, 0.95f, -0.58f);
        pen.arrow(0.95f, 0.58f, 0.34f, 0.0f);
        pen.dot(-0.34f, 0.0f, 0.042f);
        pen.dot(0.34f, 0.0f, 0.042f);
        pen.line(-0.85f, 0.90f, 0.85f, 0.90f, 0, 0.8f);
        pen.line(0.85f, 0.90f, 0.74f, 0.84f, 0, 0.8f);
        pen.line(0.85f, 0.90f, 0.74f, 0.96f, 0, 0.8f);
        pen.note("e-", -0.98f, -0.74f, 0.16f, NVG_ALIGN_CENTER);
        pen.note("e+", -0.98f, 0.74f, 0.16f, NVG_ALIGN_CENTER);
        pen.note("W / g", 0.0f, -0.22f, 0.15f, NVG_ALIGN_CENTER);
        pen.note("t", 0.96f, 0.90f, 0.14f);
    } else if (k == 3) {
        // 4. Collider Detector Cross-Section
        pen.arc(0.0f, 0.0f, 0.30f);
        pen.arc(0.0f, 0.0f, 0.60f);
        pen.arc(0.0f, 0.0f, 0.96f, 0.0f, kPi, 1.5f);
        pen.dot(0.0f, 0.0f, 0.04f);
        for (int tr = 0; tr < 6; ++tr) {
            const float dir = hashUnitFloat(seed, 40 + tr) * kTwoPi;
            const float bend = 0.75f + hashUnitFloat(seed, 50 + tr) * 1.15f;
            const float side = (tr & 1) ? 1.0f : -1.0f;
            const float reach = (tr % 3 == 0) ? 0.60f : 0.96f;
            const float cent = dir + side * (kPi * 0.5f);
            const float half = std::asin(std::clamp(reach / (2.0f * bend), 0.1f, 0.95f));
            pen.arc(std::cos(cent) * bend, std::sin(cent) * bend, bend, cent + kPi + side * half, half);
        }
        for (int tw = 0; tw < 8; ++tw) {
            const float a = ((tw < 4) ? 0.6f : 3.7f) + (hashUnitFloat(seed, 60 + tw) - 0.5f) * 0.65f;
            const float hgt = 0.08f + hashUnitFloat(seed, 70 + tw) * 0.24f;
            pen.line(std::cos(a) * 1.0f, std::sin(a) * 1.0f, std::cos(a) * (1.0f + hgt), std::sin(a) * (1.0f + hgt), 0, 2.2f);
        }
        pen.note((seed & 1u) ? "13 TeV" : "B = 3.8 T", -0.92f, 1.15f, 0.14f);
    } else if (k == 4) {
        // 5. Bravais Crystal Lattice + Basis Vectors
        const float gamma = (seed & 1u) ? (kPi / 3.0f) : 1.32f;
        const float pitch = 0.44f;
        const float bx = std::cos(gamma) * pitch;
        const float by = std::sin(gamma) * pitch;
        auto pos = [&](int c, int r, float& x, float& y) {
            x = (static_cast<float>(c) - 1.5f) * pitch + (static_cast<float>(r) - 1.0f) * bx;
            y = (static_cast<float>(r) - 1.0f) * by;
        };
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                float x, y, nx, ny;
                pos(c, r, x, y);
                if (c < 3) { pos(c + 1, r, nx, ny); pen.line(x, y, nx, ny); }
                if (r < 2) { pos(c, r + 1, nx, ny); pen.line(x, y, nx, ny); }
                pen.dot(x, y, 0.045f);
            }
        }
        float ox, oy, ax, ay, bx2, by2;
        pos(1, 0, ox, oy);
        pos(2, 0, ax, ay);
        pos(1, 1, bx2, by2);
        pen.line(ox, oy, ax, ay, 0, 2.1f);
        pen.line(ox, oy, bx2, by2, 0, 2.1f);
        pen.note("a", (ox + ax) * 0.5f, oy - 0.15f, 0.15f, NVG_ALIGN_CENTER);
        pen.note("b", (ox + bx2) * 0.5f - 0.14f, (oy + by2) * 0.5f, 0.15f, NVG_ALIGN_CENTER);
        pen.note("(1 1 1)", -0.82f, 0.86f, 0.14f);
    } else if (k == 5) {
        // 6. Higgs Potential Double-Well Curve
        auto curveY = [](float x) {
            const float u = x * x - 0.5f;
            return -(3.0f * u * u - 0.55f); // screen Y down -> invert
        };
        pen.line(-1.05f, 0.72f, 1.05f, 0.72f);
        pen.line(0.0f, -0.85f, 0.0f, 0.85f);
        constexpr int steps = 20;
        for (int s = 0; s < steps; ++s) {
            const float x0 = -1.0f + (static_cast<float>(s) * 2.0f) / static_cast<float>(steps);
            const float x1 = -1.0f + (static_cast<float>(s + 1) * 2.0f) / static_cast<float>(steps);
            pen.line(x0, curveY(x0), x1, curveY(x1), 0, 1.35f);
        }
        const float side = (seed & 1u) ? 1.0f : -1.0f;
        const float valley = side * 0.7071f;
        pen.arc(0.0f, curveY(0.0f) - 0.07f, 0.06f);
        pen.dot(valley, curveY(valley) - 0.07f, 0.065f);
        pen.line(valley, 0.72f, valley, curveY(valley), 5);
        pen.note("V(x)", 0.12f, -0.86f, 0.15f);
        pen.note("v = 246 GeV", -1.0f, 0.98f, 0.14f);
    } else if (k == 6) {
        // 7. Cherenkov Shockwave Light Cone
        const float sine = 0.48f;
        const float angle = std::asin(sine);
        pen.arrow(-1.02f, 0.0f, 0.98f, 0.0f, 0.92f);
        for (int wv = 0; wv < 5; ++wv) {
            const float wx = -0.80f + static_cast<float>(wv) * 0.34f;
            pen.arc(wx, 0.0f, (0.88f - wx) * sine);
            pen.dot(wx, 0.0f, 0.022f);
        }
        const float reach = 1.65f * std::cos(angle);
        for (float sgn : {-1.0f, 1.0f}) {
            pen.line(0.88f, 0.0f, 0.88f - std::cos(angle) * reach, sgn * std::sin(angle) * reach, 0, 1.45f);
            const float fx = 0.88f - std::cos(angle) * reach * 0.55f;
            const float fy = sgn * std::sin(angle) * reach * 0.55f;
            pen.wave(fx, fy, fx + std::sin(angle) * 0.42f, fy + sgn * std::cos(angle) * 0.42f, 5, 0.035f);
        }
        pen.note("v > c / n", -0.96f, 0.95f, 0.14f);
        pen.note("n = 1.33", 0.32f, -0.92f, 0.14f);
    } else {
        // 8. Bubble Chamber Opposing Magnetic Spirals
        const float vx = -0.06f;
        const float vy = 0.04f;
        pen.line(-1.02f, vy + 0.24f, vx, vy, 8);
        pen.dot(vx, vy, 0.032f);
        auto drawSpiral = [&](float rad, float shrink, float dir, float flip) {
            for (int turn = 0; turn < 5; ++turn) {
                const float r = rad - static_cast<float>(turn) * shrink;
                if (r <= 0.04f) break;
                const float cxS = vx + dir * (rad - ((turn % 2 == 0) ? 0.0f : shrink));
                pen.arc(cxS, vy, r, ((turn % 2 == 0) ? 1.0f : -1.0f) * flip * (kPi * 0.5f), kPi * 0.5f);
            }
        };
        drawSpiral(0.36f, 0.07f, -1.0f, 1.0f);
        drawSpiral(0.42f, 0.08f, 1.0f, -1.0f);
        pen.line(vx, vy, vx + 0.95f, vy - 0.28f);
        pen.line(vx, vy, vx + 0.92f, vy + 0.34f);
        for (int c = 0; c < 2; ++c) {
            const float fx = (c == 0) ? -0.82f : 0.82f;
            const float fy = (c == 0) ? 0.82f : -0.78f;
            pen.line(fx - 0.10f, fy, fx + 0.10f, fy);
            pen.line(fx, fy - 0.10f, fx, fy + 0.10f);
        }
        pen.note("B = 2 T", 0.30f, 0.94f, 0.14f);
        pen.note("p = 0.3 B r", -0.92f, -0.92f, 0.14f);
    }
}

// ============================================================================
// Claddagh Layout Helpers (claddaghLayout.ts + CladdaghRingLine.tsx)
// ============================================================================

float normalizeReadableDeg(float deg) {
    while (deg > 90.0f) deg -= 180.0f;
    while (deg < -90.0f) deg += 180.0f;
    return deg;
}

struct CladdaghGlyphSample {
    std::string ch;
    double startSec = 0.0;
    double endSec = 0.0;
    float nominalAngle = 0.0f;
    float scaleFactor = 1.0f;
};

struct CladdaghDrawItem {
    std::string ch;
    float x = 0.0f;
    float y = 0.0f;
    float rotRad = 0.0f;
    float scale = 1.0f;
    float depth = 0.0f;
    float focus = 0.0f;
    float alpha = 0.0f;
    float fontSize = 52.0f;
    float glowRadius = 0.0f;
    NVGcolor color{};
    bool isChorus = false;
    bool isTranslation = false;
};

std::vector<CladdaghGlyphSample> buildCladdaghLineSamples(
    NVGcontext* vg,
    const LyricLine& line,
    double lineEndSec,
    float fontSize,
    float radiusPx) {
    std::vector<CladdaghGlyphSample> out;
    if (line.text.empty()) return out;

    setFontSafe(vg, "sans");
    nvgFontSize(vg, fontSize);

    // Build grapheme list with exact per-word timing if present, or even distribution across line
    if (line.hasWordTiming && !line.words.empty()) {
        for (const auto& wd : line.words) {
            const auto cps = splitUtf8Codepoints(wd.text);
            const double dur = std::max(0.06, wd.endSec - wd.startSec);
            const std::size_t cnt = std::max<std::size_t>(1, cps.size());
            for (std::size_t j = 0; j < cps.size(); ++j) {
                CladdaghGlyphSample s{};
                s.ch = cps[j];
                s.startSec = wd.startSec + (dur * static_cast<double>(j)) / static_cast<double>(cnt);
                s.endSec = wd.startSec + (dur * static_cast<double>(j + 1)) / static_cast<double>(cnt);
                out.push_back(std::move(s));
            }
            if (wd.endsWithSpace) {
                CladdaghGlyphSample sp{};
                sp.ch = " ";
                sp.startSec = wd.endSec;
                sp.endSec = wd.endSec;
                out.push_back(std::move(sp));
            }
        }
    } else {
        const auto cps = splitUtf8Codepoints(line.text);
        const double dur = std::max(0.35, lineEndSec - line.startSec);
        const std::size_t cnt = std::max<std::size_t>(1, cps.size());
        for (std::size_t j = 0; j < cps.size(); ++j) {
            CladdaghGlyphSample s{};
            s.ch = cps[j];
            s.startSec = line.startSec + (dur * static_cast<double>(j)) / static_cast<double>(cnt);
            s.endSec = line.startSec + (dur * static_cast<double>(j + 1)) / static_cast<double>(cnt);
            out.push_back(std::move(s));
        }
    }

    if (out.empty()) return out;

    // Measure cumulative advance offsets with upstream base tracking 0.18em
    std::vector<float> offsets(out.size() + 1, 0.0f);
    const float baseTracking = fontSize * 0.18f;
    for (std::size_t i = 0; i < out.size(); ++i) {
        float adv = 0.0f;
        if (out[i].ch == " ") {
            adv = fontSize * 0.36f;
        } else {
            adv = nvgTextBounds(vg, 0.0f, 0.0f, out[i].ch.c_str(), nullptr, nullptr);
            if (adv < 2.0f) adv = fontSize * 0.62f;
        }
        offsets[i + 1] = offsets[i] + adv + (i + 1 < out.size() ? baseTracking : 0.0f);
    }

    const float totalW = offsets.back();
    const float safeR = std::max(radiusPx, fontSize * 2.0f);
    const float totalSpan = totalW / safeR;
    constexpr float kMaxArcSpan = 4.25f;
    const float scaleFactor = (totalSpan > kMaxArcSpan) ? (kMaxArcSpan / totalSpan) : 1.0f;

    for (std::size_t i = 0; i < out.size(); ++i) {
        const float centerPx = (offsets[i] + offsets[i + 1]) * 0.5f;
        const float startAngle = centerPx / safeR;
        out[i].nominalAngle = (startAngle - totalSpan * 0.5f) * scaleFactor;
        out[i].scaleFactor = scaleFactor;
    }
    return out;
}

float computeCladdaghWordOffset(const std::vector<CladdaghGlyphSample>& samples, double curSec, double renderEndSec) {
    if (samples.empty()) return 0.0f;
    const double firstStart = samples.front().startSec;
    const double lastEnd = std::max(samples.back().endSec, renderEndSec);
    if (curSec <= firstStart) return samples.front().nominalAngle;
    if (curSec >= lastEnd) return samples.back().nominalAngle;

    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& s = samples[i];
        if (curSec <= s.endSec) {
            const double dur = std::max(0.03, s.endSec - s.startSec);
            const float frac = static_cast<float>(std::clamp((curSec - s.startSec) / dur, 0.0, 1.0));
            const float prevAng = (i > 0) ? samples[i - 1].nominalAngle : s.nominalAngle;
            return prevAng + (s.nominalAngle - prevAng) * frac;
        }
    }
    return samples.back().nominalAngle;
}

// ============================================================================
// Monet Floating Minimalist Lineart Motifs (MonetFloatingDecor.tsx)
// ============================================================================

void drawMonetDecorGlyph(NVGcontext* vg, int kind, float size, NVGcolor col) {
    const float r = size * 0.44f;
    nvgStrokeColor(vg, col);
    nvgStrokeWidth(vg, 1.25f);
    nvgLineCap(vg, NVG_ROUND);
    nvgLineJoin(vg, NVG_ROUND);

    const int k = kind % 5;
    if (k == 0) {
        // Botanical leaf outline + central vein
        nvgBeginPath(vg);
        nvgMoveTo(vg, 0.0f, -r);
        nvgQuadTo(vg, r * 0.78f, -r * 0.25f, 0.0f, r);
        nvgQuadTo(vg, -r * 0.78f, -r * 0.25f, 0.0f, -r);
        nvgMoveTo(vg, 0.0f, -r * 0.75f);
        nvgLineTo(vg, 0.0f, r * 0.92f);
        nvgStroke(vg);
    } else if (k == 1) {
        // Fine 4-point impressionist sparkle
        nvgBeginPath(vg);
        const float pinch = r * 0.16f;
        nvgMoveTo(vg, 0.0f, -r);
        nvgQuadTo(vg, pinch, -pinch, r, 0.0f);
        nvgQuadTo(vg, pinch, pinch, 0.0f, r);
        nvgQuadTo(vg, -pinch, pinch, -r, 0.0f);
        nvgQuadTo(vg, -pinch, -pinch, 0.0f, -r);
        nvgClosePath(vg);
        nvgStroke(vg);
    } else if (k == 2) {
        // Water-lily concentric ripple
        nvgBeginPath(vg);
        nvgCircle(vg, 0.0f, 0.0f, r);
        nvgStroke(vg);
        nvgBeginPath(vg);
        nvgCircle(vg, 0.0f, 0.0f, r * 0.56f);
        nvgStroke(vg);
    } else if (k == 3) {
        // Geometric diamond frame
        nvgBeginPath(vg);
        nvgMoveTo(vg, 0.0f, -r);
        nvgLineTo(vg, r * 0.72f, 0.0f);
        nvgLineTo(vg, 0.0f, r);
        nvgLineTo(vg, -r * 0.72f, 0.0f);
        nvgClosePath(vg);
        nvgStroke(vg);
    } else {
        // Delicate musical eighth note
        nvgBeginPath(vg);
        nvgEllipse(vg, -r * 0.22f, r * 0.42f, r * 0.26f, r * 0.18f);
        nvgMoveTo(vg, r * 0.04f, r * 0.36f);
        nvgLineTo(vg, r * 0.04f, -r * 0.65f);
        nvgQuadTo(vg, r * 0.58f, -r * 0.52f, r * 0.44f, -r * 0.08f);
        nvgStroke(vg);
    }
}

} // namespace

// ============================================================================
// 9. Hanabi (花火) — Japanese Firework PV + Collage Stickers + Whip Transitions
// ============================================================================

void LyricStageRenderer::drawHanabi(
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
    (void)dtSec;
    nvgSave(vg);

    const std::uint32_t seed = songProgram_.songSeed;
    const auto* para = (q.activeIndex >= 0) ? songProgram_.spanForLine(q.activeIndex) : nullptr;
    const bool isChorus = para ? para->isChorus : false;

    // 1) Resolve paragraph whip/ascend/flash/bloom transition transform (exact hanabiTransitions.ts)
    float transY = 0.0f;
    float transScale = 1.0f;
    float transRot = hanabiRot_;
    float flashVeil = 0.0f;
    if (hanabiTransTimer_ < 0.999f) {
        const float tp = std::clamp(hanabiTransTimer_, 0.0f, 1.0f);
        if (hanabiTransKind_ == 0) {
            // ascend: drops in from above with launch curve & whip rotation
            const float k = hanabiLaunchCurve(1.0f - tp);
            transY = -h * 0.22f * k;
            transRot += -0.32f * k;
        } else if (hanabiTransKind_ == 1) {
            // flash: crisp zoom + luminous white flash pop
            const float near = 1.0f - easeSeptic(tp);
            transScale = 1.0f + 0.055f * near;
            transRot += -0.10f * near;
            flashVeil = 0.36f * near * near;
        } else {
            // bloom: swells into frame cleanly
            const float k = 1.0f - easeSeptic(tp);
            transScale = 1.0f - 0.09f * k;
            transRot += -0.20f * k;
        }
    }

    // Subtle twilight/festive sky atmosphere tint so fireworks glow vividly
    {
        NVGpaint sky = nvgLinearGradient(
            vg, 0.0f, 0.0f, 0.0f, h,
            pal.isDaylight
                ? nvgRGBAf(0.98f, 0.95f, 1.0f, 0.14f)
                : nvgRGBAf(0.06f, 0.04f, 0.14f, 0.34f),
            pal.isDaylight
                ? nvgRGBAf(1.0f, 0.92f, 0.96f, 0.10f)
                : nvgRGBAf(0.14f, 0.06f, 0.18f, 0.22f));
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, 0.0f, w, h);
        nvgFillPaint(vg, sky);
        nvgFill(vg);
    }

    // Apply rising camera & transition transform around screen center
    nvgSave(vg);
    nvgTranslate(vg, w * 0.5f, h * 0.5f + transY);
    nvgRotate(vg, transRot * 0.45f);
    nvgScale(vg, transScale, transScale);
    nvgTranslate(vg, -w * 0.5f, -h * 0.5f);

    // 2) Rising Collage Decorative Strips (35mm film strip, scalloped lace, scissor cut line, washi tape)
    const float worldSpan = h + 260.0f;
    for (int s = 0; s < 3; ++s) {
        const float baseY = hashUnitFloat(seed, 410 + s) * worldSpan;
        const float sy = std::fmod(baseY + hanabiWorldY_ * (0.38f + static_cast<float>(s) * 0.14f), worldSpan) - 130.0f;
        const float sx = (s == 0) ? w * 0.16f : (s == 1 ? w * 0.84f : w * 0.52f);
        const float ang = ((s % 2 == 0) ? -1.0f : 1.0f) * (0.14f + hashUnitFloat(seed, 430 + s) * 0.22f);
        const float len = (s == 2) ? w * 0.72f : 360.0f;
        const float thick = (s == 0) ? 54.0f : (s == 1 ? 34.0f : 26.0f);
        const int kind = (static_cast<int>(seed % 4u) + s) % 4;
        drawHanabiCollageStrip(
            vg, sx, sy, len, thick, ang, kind,
            static_cast<int>(seed % 6u) + s * 2, pal, timeSec + static_cast<float>(s) * 1.7f,
            (s == 2 ? 0.38f : 0.62f) * stageLayerAlpha_);
    }

    // 3) Rising Die-Cut Collage Stickers (white-bordered heart/star/sparkle/flower/cloud/ribbon/cat)
    for (int i = 0; i < 8; ++i) {
        const float sideX = ((i & 1) == 0)
            ? (w * (0.07f + hashUnitFloat(seed, 510 + i) * 0.22f))
            : (w * (0.71f + hashUnitFloat(seed, 510 + i) * 0.22f));
        const float parallax = 0.55f + hashUnitFloat(seed, 530 + i) * 0.45f;
        const float baseY = hashUnitFloat(seed, 550 + i) * worldSpan;
        const float sy = std::fmod(baseY + hanabiWorldY_ * parallax, worldSpan) - 120.0f;
        const float bobX = std::sin(timeSec * (1.2f + static_cast<float>(i) * 0.18f) + static_cast<float>(i)) * 10.0f;
        const float rot = (hashUnitFloat(seed, 570 + i) - 0.5f) * 0.55f
                        + std::sin(timeSec * 1.6f + static_cast<float>(i) * 1.3f) * 0.10f;
        const float rad = (20.0f + hashUnitFloat(seed, 590 + i) * 16.0f) * (1.0f + smoothBeat_ * 0.12f);
        const NVGcolor fillC = hanabiCandyColor(i + static_cast<int>(seed % 6u), pal, 1.0f);
        if ((i % 3) == 2) {
            // Upstream collagePainters.ts icon sticker (shared 20-icon FoliaVectorIcons library!)
            drawFoliaIconSticker(vg, pickFoliaIcon(seed, 590 + i), sideX + bobX, sy, rad * 0.92f, rot, fillC, 0.88f * stageLayerAlpha_);
        } else {
            drawDieCutSticker(vg, sideX + bobX, sy, rad, rot, i + static_cast<int>(seed % 7u), fillC, 0.86f * stageLayerAlpha_);
        }
    }

    // 4) Firework Launch Trails & Chrysanthemum/Willow Bursts (line-scheduled + real beat-triggered!)
    std::vector<StageBloomEmitter> bloomEmitters;
    bloomEmitters.reserve(StageGlEffects::kMaxBloomEmitters);

    // Scheduled deterministic bursts anchored to recent & active lyric lines
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const int startIdx = std::max(0, q.activeIndex - 2);
        const int endIdx = std::min(static_cast<int>(doc.lines.size()) - 1, q.activeIndex + 1);
        for (int idx = startIdx; idx <= endIdx; ++idx) {
            const auto& ln = doc.lines[static_cast<std::size_t>(idx)];
            const float age = static_cast<float>(curSec - ln.startSec);
            const std::uint32_t bSeed = seed ^ static_cast<std::uint32_t>(idx * 2654435761u);
            const float bx = w * (0.14f + hashUnitFloat(bSeed, 1) * 0.72f);
            const float by = h * (0.14f + hashUnitFloat(bSeed, 2) * 0.34f);
            drawHanabiFirework(
                vg, bx, by, isChorus ? 1.15f : 0.92f, age, bSeed,
                idx % 6, isChorus, pal, stageLayerAlpha_, bloomEmitters, w, h);

            // Second companion sky burst on chorus lines
            if (isChorus) {
                const float bx2 = w * (1.0f - (0.14f + hashUnitFloat(bSeed, 7) * 0.72f));
                const float by2 = h * (0.18f + hashUnitFloat(bSeed, 8) * 0.28f);
                drawHanabiFirework(
                    vg, bx2, by2, 0.88f, age - 0.36f, bSeed ^ 0x9E3779B9u,
                    (idx + 3) % 6, true, pal, stageLayerAlpha_, bloomEmitters, w, h);
            }
        }
    } else {
        // Gentle periodic fireworks during instrumental/intro
        const int slot = static_cast<int>(std::floor(timeSec / 2.2f));
        for (int k = slot - 1; k <= slot; ++k) {
            if (k < 0) continue;
            const float age = timeSec - static_cast<float>(k) * 2.2f;
            const std::uint32_t bSeed = seed ^ static_cast<std::uint32_t>(k * 2246822519u);
            const float bx = w * (0.16f + hashUnitFloat(bSeed, 1) * 0.68f);
            const float by = h * (0.18f + hashUnitFloat(bSeed, 2) * 0.32f);
            drawHanabiFirework(
                vg, bx, by, 0.95f, age, bSeed, k % 6, false, pal, stageLayerAlpha_, bloomEmitters, w, h);
        }
    }

    // Live beat-triggered bursts from audio kick/downbeat impulses
    for (int i = 0; i < 6; ++i) {
        if (hanabiBeatBurstAge_[static_cast<std::size_t>(i)] < 0.0f) continue;
        const std::uint32_t bSeed = seed ^ static_cast<std::uint32_t>((i + 17) * 1597334677u);
        drawHanabiFirework(
            vg,
            hanabiBeatBurstX_[static_cast<std::size_t>(i)] * w,
            hanabiBeatBurstY_[static_cast<std::size_t>(i)] * h,
            isChorus ? 1.05f : 0.82f,
            hanabiBeatBurstAge_[static_cast<std::size_t>(i)],
            bSeed, (i * 2 + 1) % 6, isChorus, pal, stageLayerAlpha_, bloomEmitters, w, h);
    }

    // 5) Expressive Pop Lyrics + Diagonal Outline Echo Band
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
        const double lineEnd = resolveLineEndSec(doc, q.activeIndex);
        const float enterE = easeOutBack(std::clamp(lineEnterTimer_ / 0.34f, 0.0f, 1.0f));
        const NVGcolor accentCandy = hanabiCandyColor(q.activeIndex % 6, pal, 1.0f);

        // Background diagonal echo strip repeating the lyric softly
        if (!line.text.empty()) {
            nvgSave(vg);
            nvgTranslate(vg, w * 0.5f, h * 0.50f);
            nvgRotate(vg, ((q.activeIndex & 1) == 0 ? -0.06f : 0.06f));
            setFontSafe(vg, "sans");
            nvgFontSize(vg, 64.0f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            const float drift = std::fmod(timeSec * 36.0f, 420.0f) - 210.0f;
            nvgFillColor(vg, withAlpha(accentCandy, (pal.isDaylight ? 0.11f : 0.09f)));
            const std::string echoTxt = truncateUtf8(line.text, 18);
            nvgText(vg, drift, -62.0f, echoTxt.c_str(), nullptr);
            nvgText(vg, -drift, 68.0f, echoTxt.c_str(), nullptr);
            nvgRestore(vg);
        }

        // Main sticker-styled kinetic lyric centered in sky
        const float baseFontSize = isChorus ? 52.0f : 44.0f;
        const float maxW = w * 0.78f;
        setFontSafe(vg, "sans");
        nvgFontSize(vg, baseFontSize);
        const auto wrapped = wrapTextLines(vg, line.text, maxW, 2);
        const float lineH = baseFontSize * 1.26f;
        const float baseY = h * 0.50f - (static_cast<float>(wrapped.size() - 1) * lineH) * 0.5f;

        // Add subtle focal bloom emitter behind active lyric
        if (bloomEmitters.size() < static_cast<std::size_t>(StageGlEffects::kMaxBloomEmitters)) {
            StageBloomEmitter em{};
            em.x = 0.5f;
            em.y = 0.50f;
            em.rx = 0.26f;
            em.ry = 0.08f;
            em.r = accentCandy.r;
            em.g = accentCandy.g;
            em.b = accentCandy.b;
            em.intensity = 0.42f + hanabiChorusWeight_ * 0.48f + smoothBeat_ * 0.24f;
            em.ringMode = 0.0f;
            em.softness = 0.72f;
            bloomEmitters.push_back(em);
        }

        nvgSave(vg);
        const float beatScale = (0.94f + 0.06f * enterE) * (1.0f + smoothBeat_ * (isChorus ? 0.055f : 0.028f));
        const float tilt = ((q.activeIndex & 1) == 0 ? -0.022f : 0.022f) + std::sin(timeSec * 2.4f) * 0.008f;
        nvgTranslate(vg, w * 0.5f, h * 0.50f);
        nvgRotate(vg, tilt);
        nvgScale(vg, beatScale, beatScale);
        nvgTranslate(vg, -w * 0.5f, -h * 0.50f);

        const float lineProg = static_cast<float>(std::clamp(
            (curSec - line.startSec) / std::max(0.25, lineEnd - line.startSec), 0.0, 1.0));

        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        for (std::size_t r = 0; r < wrapped.size(); ++r) {
            const float ly = baseY + static_cast<float>(r) * lineH;
            const char* txt = wrapped[r].c_str();

            // Hard plum pop drop-shadow
            nvgFillColor(vg, nvgRGBA(43, 31, 61, pal.isDaylight ? 140 : 210));
            nvgText(vg, w * 0.5f + 4.0f, ly + 5.0f, txt, nullptr);

            // Soft crisp glow rim (4-offset sticker outline)
            const NVGcolor rimCol = pal.isDaylight
                ? nvgRGBA(255, 255, 255, 235)
                : withAlpha(accentCandy, 0.58f + smoothBeat_ * 0.25f);
            nvgFillColor(vg, rimCol);
            nvgText(vg, w * 0.5f - 2.0f, ly, txt, nullptr);
            nvgText(vg, w * 0.5f + 2.0f, ly, txt, nullptr);
            nvgText(vg, w * 0.5f, ly - 2.0f, txt, nullptr);
            nvgText(vg, w * 0.5f, ly + 2.0f, txt, nullptr);

            // Primary bright lyric ink
            const NVGcolor mainInk = pal.isDaylight
                ? nvgRGB(43, 31, 61)
                : mixNvg(nvgRGB(255, 255, 255), accentCandy, 0.14f + 0.16f * lineProg);
            nvgFillColor(vg, mainInk);
            nvgText(vg, w * 0.5f, ly, txt, nullptr);
        }

        // Translation inside rounded candy-outlined pill directly below lyric
        if (!line.translation.empty()) {
            const float ty = baseY + static_cast<float>(wrapped.size()) * lineH + 14.0f;
            const std::string sub = truncateUtf8(line.translation, 38);
            nvgFontSize(vg, 19.0f);
            const float sw = nvgTextBounds(vg, 0.0f, 0.0f, sub.c_str(), nullptr, nullptr);
            const float pillW = std::min(w * 0.72f, sw + 34.0f);
            const float pillH = 34.0f;

            nvgBeginPath(vg);
            nvgRoundedRect(vg, w * 0.5f - pillW * 0.5f + 2.5f, ty - pillH * 0.5f + 3.0f, pillW, pillH, pillH * 0.5f);
            nvgFillColor(vg, nvgRGBA(43, 31, 61, 120));
            nvgFill(vg);

            nvgBeginPath(vg);
            nvgRoundedRect(vg, w * 0.5f - pillW * 0.5f, ty - pillH * 0.5f, pillW, pillH, pillH * 0.5f);
            nvgFillColor(vg, pal.isDaylight ? nvgRGBA(255, 255, 255, 224) : nvgRGBA(24, 18, 42, 196));
            nvgFill(vg);
            nvgStrokeColor(vg, withAlpha(accentCandy, 0.85f));
            nvgStrokeWidth(vg, 1.8f);
            nvgStroke(vg);

            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, pal.isDaylight ? nvgRGB(43, 31, 61) : nvgRGBA(255, 255, 255, 236));
            nvgText(vg, w * 0.5f, ty + 1.0f, sub.c_str(), nullptr);
        }
        nvgRestore(vg);
    } else if (track) {
        // Opening pop sticker title card during intro / instrumental
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 48.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        const std::string titleTxt = truncateUtf8(track->title, 26);
        const NVGcolor c = hanabiCandyColor(0, pal, 1.0f);
        nvgFillColor(vg, nvgRGBA(43, 31, 61, 195));
        nvgText(vg, w * 0.5f + 4.0f, h * 0.48f + 5.0f, titleTxt.c_str(), nullptr);
        nvgFillColor(vg, nvgRGB(255, 255, 255));
        nvgText(vg, w * 0.5f - 2.0f, h * 0.48f, titleTxt.c_str(), nullptr);
        nvgText(vg, w * 0.5f + 2.0f, h * 0.48f, titleTxt.c_str(), nullptr);
        nvgText(vg, w * 0.5f, h * 0.48f - 2.0f, titleTxt.c_str(), nullptr);
        nvgText(vg, w * 0.5f, h * 0.48f + 2.0f, titleTxt.c_str(), nullptr);
        nvgFillColor(vg, c);
        nvgText(vg, w * 0.5f, h * 0.48f, titleTxt.c_str(), nullptr);

        if (!track->artist.empty()) {
            nvgFontSize(vg, 20.0f);
            nvgFillColor(vg, pal.isDaylight ? nvgRGBA(43, 31, 61, 210) : nvgRGBA(255, 255, 255, 210));
            nvgText(vg, w * 0.5f, h * 0.48f + 46.0f, truncateUtf8(track->artist, 30).c_str(), nullptr);
        }
    }

    nvgRestore(vg); // End world camera transform

    // 6) Full-screen Dual-Kawase HDR Bloom (base glow + chorus surge matching hanabiScreenBloom.ts)
    if (!bloomEmitters.empty()) {
        const float bloomOpacity = (0.34f + hanabiChorusWeight_ * 0.36f + smoothBeat_ * 0.14f) * stageLayerAlpha_;
        glFx_.renderBloomPass(
            vg, 0.0f, 0.0f, w, h,
            bloomEmitters.data(), static_cast<int>(bloomEmitters.size()),
            bloomOpacity, 0.0028f, pal.isDaylight);
    }

    // Brief optical flash veil on 'flash' paragraph transitions
    if (flashVeil > 0.008f) {
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, 0.0f, w, h);
        nvgFillColor(vg, nvgRGBAf(1.0f, 0.98f, 1.0f, flashVeil * stageLayerAlpha_));
        nvgFill(vg);
    }

    nvgRestore(vg);
}

// ============================================================================
// 10. Metaphor (隐喻) — 2-Pass GLSL Ink/Halftone/Sandpaper + Scientific Lineart
// ============================================================================

void LyricStageRenderer::drawMetaphor(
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
    (void)dtSec;
    nvgSave(vg);

    const std::uint32_t seed = songProgram_.songSeed;
    const auto colors = resolveMetaphorColors(pal);
    const auto* para = (q.activeIndex >= 0) ? songProgram_.spanForLine(q.activeIndex) : nullptr;
    const bool isChorus = para ? para->isChorus : false;
    const std::uint32_t cueSeed = seed ^ static_cast<std::uint32_t>(std::max(0, q.activeIndex + 1) * 2654435761u);

    // 1) Build 24 organic colliding metaballs + orbital rings + drafting bars + sine waves for Pass 1/2 GLSL
    MetaphorFieldParams mp{};
    mp.timeSec = timeSec;
    mp.flow = 0.72f + smoothMid_ * 0.22f;
    mp.grain = 0.85f;
    mp.dotSize = 5.4f;
    mp.dotAngle = 0.5236f; // 30 deg printmaking halftone screen
    mp.flood = metaphorFlood_;
    mp.invert = metaphorInvert_;
    mp.seed = hashUnitFloat(seed, 99);
    mp.seeThrough = 0.0f;
    mp.paperR = colors.paper.r;   mp.paperG = colors.paper.g;   mp.paperB = colors.paper.b;
    mp.inkR = colors.ink.r;       mp.inkG = colors.ink.g;       mp.inkB = colors.ink.b;
    mp.accentR = colors.accent.r; mp.accentG = colors.accent.g; mp.accentB = colors.accent.b;
    mp.toneR = colors.tone.r;     mp.toneG = colors.tone.g;     mp.toneB = colors.tone.b;
    mp.opacity = stageLayerAlpha_;

    int n = 0;
    auto pushShape = [&](const MetaphorInkShape& s) {
        if (n < MetaphorFieldParams::kMaxShapes) {
            mp.shapes[static_cast<std::size_t>(n++)] = s;
        }
    };

    // (a) 10 colliding ink & accent metaballs orbiting gracefully around the periphery (keeping center legible)
    for (int i = 0; i < 10; ++i) {
        const float baseAng = (static_cast<float>(i) / 10.0f) * kTwoPi + hashUnitFloat(cueSeed, i * 3) * 0.5f;
        const float orbitSpeed = ((i & 1) ? 0.16f : -0.14f) * (0.75f + hashUnitFloat(seed, 10 + i) * 0.55f);
        const float ang = baseAng + timeSec * orbitSpeed;
        const float radX = 0.34f + hashUnitFloat(cueSeed, 20 + i) * 0.16f + std::sin(timeSec * 0.9f + static_cast<float>(i)) * 0.04f;
        const float radY = 0.30f + hashUnitFloat(cueSeed, 40 + i) * 0.16f;
        const float beatGrow = 1.0f + smoothBass_ * 0.18f + smoothKick_ * 0.16f;
        const float sz = (0.045f + hashUnitFloat(cueSeed, 60 + i) * 0.062f) * beatGrow;

        MetaphorInkShape blob{};
        blob.x = 0.5f + std::cos(ang) * radX;
        blob.y = 0.5f + std::sin(ang) * radY;
        blob.sx = sz;
        blob.sy = sz * (0.85f + hashUnitFloat(seed, 80 + i) * 0.35f);
        blob.rot = ang * 0.5f;
        blob.kind = 0.0f; // Metaball
        const bool isAccentBlob = (i == 2 || i == 7 || (isChorus && i == 5));
        blob.inkR = isAccentBlob ? 0.10f : ((i % 3 == 0) ? 0.95f : 0.35f);
        blob.toneG = (i % 3 == 0) ? 0.45f : 0.85f;
        blob.accentB = isAccentBlob ? 1.15f : 0.0f;
        pushShape(blob);
    }

    // (b) 3 large halftone orbital rings framing the paper composition
    for (int r = 0; r < 3; ++r) {
        MetaphorInkShape ring{};
        ring.x = 0.5f + (hashUnitFloat(cueSeed, 100 + r) - 0.5f) * 0.36f;
        ring.y = 0.5f + (hashUnitFloat(cueSeed, 110 + r) - 0.5f) * 0.28f;
        ring.sx = 0.14f + static_cast<float>(r) * 0.10f + smoothBeat_ * 0.015f;
        ring.sy = ring.sx;
        ring.rot = timeSec * (r == 1 ? -0.15f : 0.12f);
        ring.kind = 1.0f; // Ring
        ring.inkR = (r == 0) ? 0.55f : 0.0f;
        ring.toneG = 0.82f;
        ring.accentB = (r == 2 && isChorus) ? 0.65f : 0.0f;
        pushShape(ring);
    }

    // (c) 4 architectural drafting bars / dashed halftone guide rules around lyric block
    for (int b = 0; b < 4; ++b) {
        MetaphorInkShape bar{};
        const bool horiz = (b < 2);
        bar.x = horiz ? 0.5f : (b == 2 ? 0.12f : 0.88f);
        bar.y = horiz ? (b == 0 ? 0.22f : 0.78f) : 0.5f;
        bar.sx = horiz ? 0.34f : 0.22f;
        bar.sy = 0.0045f;
        bar.rot = horiz ? 0.0f : (kPi * 0.5f);
        bar.kind = 2.0f; // Bar/rule
        bar.inkR = 0.0f;
        bar.toneG = 0.75f;
        bar.accentB = 0.0f;
        bar.param = (b & 1) ? 14.0f : 0.0f;
        pushShape(bar);
    }

    // (d) 2 propagating halftone sine waves behind the central spread
    for (int wv = 0; wv < 2; ++wv) {
        MetaphorInkShape wave{};
        wave.x = 0.5f;
        wave.y = (wv == 0) ? 0.34f : 0.66f;
        wave.sx = 0.40f;
        wave.sy = 0.022f + smoothMid_ * 0.018f;
        wave.rot = (wv == 0 ? -0.05f : 0.05f);
        wave.kind = 3.0f; // Wave
        wave.inkR = 0.0f;
        wave.toneG = 0.68f;
        wave.accentB = (wv == 1 && isChorus) ? 0.45f : 0.0f;
        wave.param = (wv == 0) ? 7.0f : 9.0f;
        pushShape(wave);
    }

    mp.shapeCount = n;

    // Execute real 2-pass Maxwell-safe GPU Metaphor ink + halftone + sandpaper develop shader!
    glFx_.renderMetaphorInkPass(vg, 0.0f, 0.0f, w, h, mp);

    // Resolve live ink / paper / tone / accent colors respecting current inversion factor
    const RgbColor curPaper = mixRgb(colors.paper, colors.ink, metaphorInvert_);
    const RgbColor curInk = mixRgb(colors.ink, colors.paper, metaphorInvert_);
    const RgbColor curTone = mixRgb(colors.tone, curInk, 0.20f);
    const RgbColor curAccent = colors.accent;

    // Apply subtle camera zoom & tilt from metaphor cuts
    nvgSave(vg);
    nvgTranslate(vg, w * 0.5f, h * 0.5f);
    nvgRotate(vg, metaphorCamRot_);
    nvgScale(vg, metaphorCamZoom_, metaphorCamZoom_);
    nvgTranslate(vg, -w * 0.5f, -h * 0.5f);

    // 2) Crisp Scientific Lineart Diagrams placed cleanly in margins around the lyric box
    const float figAge = (q.activeIndex >= 0) ? lineEnterTimer_ : std::fmod(timeSec, 6.0f);
    const int figA = static_cast<int>((cueSeed >> 3) % 8u);
    const int figB = (figA + 1 + static_cast<int>((cueSeed >> 7) % 6u)) % 8;

    const NVGcolor figStroke = toNvg(curInk, 0.62f);
    const NVGcolor figNote = toNvg(curTone, 0.84f);

    // Left-upper or left-lower scientific illustration
    drawMetaphorScientificFigure(
        vg, figA,
        w * 0.145f,
        h * (((q.activeIndex & 1) == 0) ? 0.34f : 0.62f),
        std::min(w, h) * 0.135f,
        (hashUnitFloat(cueSeed, 201) - 0.5f) * 0.16f,
        figAge, timeSec, cueSeed, figStroke, figNote);

    // Right-lower or right-upper complementary scientific illustration
    drawMetaphorScientificFigure(
        vg, figB,
        w * 0.855f,
        h * (((q.activeIndex & 1) == 0) ? 0.63f : 0.35f),
        std::min(w, h) * 0.135f,
        (hashUnitFloat(cueSeed, 202) - 0.5f) * 0.16f,
        std::max(0.0f, figAge - 0.18f), timeSec, cueSeed ^ 0x517CC1B7u, figStroke, figNote);

    // 3) Editorial Drafting Frame & Cue Metadata (line index + timecode)
    const float boxHalfW = w * 0.32f;
    const float boxHalfH = h * 0.17f;
    const float bx0 = w * 0.5f - boxHalfW;
    const float bx1 = w * 0.5f + boxHalfW;
    const float by0 = h * 0.5f - boxHalfH;
    const float by1 = h * 0.5f + boxHalfH;
    const float tick = 14.0f;

    nvgBeginPath(vg);
    // 4 crisp drafting corner ticks around central lyric plate
    nvgMoveTo(vg, bx0, by0 + tick); nvgLineTo(vg, bx0, by0); nvgLineTo(vg, bx0 + tick, by0);
    nvgMoveTo(vg, bx1 - tick, by0); nvgLineTo(vg, bx1, by0); nvgLineTo(vg, bx1, by0 + tick);
    nvgMoveTo(vg, bx0, by1 - tick); nvgLineTo(vg, bx0, by1); nvgLineTo(vg, bx0 + tick, by1);
    nvgMoveTo(vg, bx1 - tick, by1); nvgLineTo(vg, bx1, by1); nvgLineTo(vg, bx1, by1 - tick);
    nvgStrokeColor(vg, toNvg(curInk, 0.42f));
    nvgStrokeWidth(vg, 1.25f);
    nvgStroke(vg);

    setFontSafe(vg, "sans");
    nvgFontSize(vg, 12.5f);
    nvgFillColor(vg, toNvg(curTone, 0.85f));
    if (q.activeIndex >= 0 && !doc.lines.empty()) {
        char idxBuf[32];
        std::snprintf(idxBuf, sizeof(idxBuf), "FIG.%02d / %02d", q.activeIndex + 1, static_cast<int>(doc.lines.size()));
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BOTTOM);
        nvgText(vg, bx0 + 4.0f, by0 - 8.0f, idxBuf, nullptr);

        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_BOTTOM);
        nvgText(vg, bx1 - 4.0f, by0 - 8.0f, fmtTimeCode(curSec).c_str(), nullptr);
    }

    // 4) Ink-Condensing Active Lyrics (paper-contrast halo + word-by-word ink snap + accent keyword)
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
        const double lineEnd = resolveLineEndSec(doc, q.activeIndex);
        const auto units = buildCjkSemanticUnits(line, 10);
        const float fontSize = isChorus ? 46.0f : 40.0f;
        setFontSafe(vg, "serif");
        nvgFontSize(vg, fontSize);

        // Compute horizontal layout of semantic units (fallback to wrapped single block if wide)
        float totalW = 0.0f;
        std::vector<float> unitW;
        unitW.reserve(units.size());
        for (const auto& u : units) {
            const float uw = nvgTextBounds(vg, 0.0f, 0.0f, u.text.c_str(), nullptr, nullptr);
            unitW.push_back(uw);
            totalW += uw;
        }
        const float gapPx = (units.size() > 1) ? 4.0f : 0.0f;
        totalW += gapPx * static_cast<float>(std::max<std::size_t>(1, units.size()) - 1);

        const float revealScale = 0.94f + 0.06f * easeOutCubic(std::clamp(lineEnterTimer_ / 0.28f, 0.0f, 1.0f));
        const float beatPunch = 1.0f + smoothBeat_ * 0.025f;

        nvgSave(vg);
        nvgTranslate(vg, w * 0.5f, h * 0.49f);
        nvgScale(vg, revealScale * beatPunch, revealScale * beatPunch);
        nvgTranslate(vg, -w * 0.5f, -h * 0.49f);

        if (totalW <= w * 0.62f && !units.empty()) {
            float cursorX = w * 0.5f - totalW * 0.5f;
            const float centerY = h * 0.49f;
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            const double dur = std::max(0.25, lineEnd - line.startSec);

            for (std::size_t i = 0; i < units.size(); ++i) {
                const auto& u = units[i];
                const double uStart = (u.endSec > u.startSec)
                    ? u.startSec
                    : (line.startSec + dur * static_cast<double>(i) / static_cast<double>(units.size()));
                const double uEnd = (u.endSec > u.startSec)
                    ? u.endSec
                    : (line.startSec + dur * static_cast<double>(i + 1) / static_cast<double>(units.size()));
                const float prog = static_cast<float>(std::clamp((curSec - uStart) / std::max(0.05, uEnd - uStart), 0.0, 1.0));
                const bool isSung = (curSec >= uStart);
                const bool isCurrentWord = (curSec >= uStart && curSec <= uEnd + 0.14);

                const float wordScale = isCurrentWord ? (1.0f + std::sin(prog * kPi) * 0.08f) : 1.0f;
                const float wx = cursorX + unitW[i] * 0.5f;

                nvgSave(vg);
                nvgTranslate(vg, wx, centerY);
                nvgScale(vg, wordScale, wordScale);

                // Subtle paper halo behind glyphs so ink stays razor-sharp even over metaball edges
                nvgFillColor(vg, toNvg(curPaper, 0.65f));
                nvgText(vg, -unitW[i] * 0.5f + 1.5f, 1.5f, u.text.c_str(), nullptr);
                nvgText(vg, -unitW[i] * 0.5f - 1.5f, -1.5f, u.text.c_str(), nullptr);

                const RgbColor inkCol = u.isKeyword && isSung
                    ? curAccent
                    : (isSung ? curInk : mixRgb(curTone, curPaper, 0.35f));
                nvgFillColor(vg, toNvg(inkCol, isSung ? 0.98f : 0.68f));
                nvgText(vg, -unitW[i] * 0.5f, 0.0f, u.text.c_str(), nullptr);

                // Vermilion editorial underline on active keyword
                if (u.isKeyword && isSung) {
                    nvgBeginPath(vg);
                    nvgMoveTo(vg, -unitW[i] * 0.5f, fontSize * 0.52f);
                    nvgLineTo(vg, -unitW[i] * 0.5f + unitW[i] * std::max(0.25f, prog), fontSize * 0.52f);
                    nvgStrokeColor(vg, toNvg(curAccent, 0.92f));
                    nvgStrokeWidth(vg, 2.4f);
                    nvgStroke(vg);
                }

                nvgRestore(vg);
                cursorX += unitW[i] + gapPx;
            }
        } else {
            // Wrapped fallback for long lines
            const auto wrapped = wrapTextLines(vg, line.text, w * 0.60f, 2);
            const float lh = fontSize * 1.24f;
            const float sy0 = h * 0.49f - (static_cast<float>(wrapped.size() - 1) * lh) * 0.5f;
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            for (std::size_t r = 0; r < wrapped.size(); ++r) {
                const float ly = sy0 + static_cast<float>(r) * lh;
                nvgFillColor(vg, toNvg(curPaper, 0.65f));
                nvgText(vg, w * 0.5f + 1.5f, ly + 1.5f, wrapped[r].c_str(), nullptr);
                nvgFillColor(vg, toNvg(curInk, 0.98f));
                nvgText(vg, w * 0.5f, ly, wrapped[r].c_str(), nullptr);
            }
        }

        // Translation printed neatly in drafting tone below
        if (!line.translation.empty()) {
            setFontSafe(vg, "sans");
            nvgFontSize(vg, 18.0f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, toNvg(curTone, 0.88f));
            nvgText(vg, w * 0.5f, by1 - 24.0f, truncateUtf8(line.translation, 44).c_str(), nullptr);
        }
        nvgRestore(vg);
    } else if (track) {
        // Interlude exhibition title plate
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 42.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, toNvg(curInk, 0.94f));
        nvgText(vg, w * 0.5f, h * 0.47f, truncateUtf8(track->title, 28).c_str(), nullptr);

        setFontSafe(vg, "sans");
        nvgFontSize(vg, 16.0f);
        nvgFillColor(vg, toNvg(curAccent, 0.90f));
        nvgText(vg, w * 0.5f, h * 0.47f + 38.0f, truncateUtf8(track->artist, 30).c_str(), nullptr);
    }

    nvgRestore(vg);
    nvgRestore(vg);
}

// ============================================================================
// 11. Claddagh (回环) — Exact 1:1 Port of 3D Tilted Elliptical Lyric Ring
// ============================================================================

void LyricStageRenderer::drawCladdagh(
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
    (void)dtSec;
    nvgSave(vg);

    const auto ui = makeUiTokens(pal);
    const float cx = w * 0.5f;
    const float cy = h * 0.49f;

    // Exact upstream CladdaghRingLine.tsx ellipse geometry
    const float baseRx = std::min(w * 0.44f, h * 0.62f);
    const float power = std::clamp(smoothPower_ + smoothKick_ * 0.25f, 0.0f, 1.0f);
    const float scaleFactor = std::min(1.0f + power * 0.25f, 1.25f);
    const float rMajor = baseRx * scaleFactor;
    const float rMinor = rMajor * 0.09f; // Slender 3D tilted ellipse
    const float ellipseTiltDeg = 45.0f + std::sin(timeSec * 0.45f) * 1.8f;
    const float thetaRot = -(ellipseTiltDeg * kPi) / 180.0f;
    const float cosRot = std::cos(thetaRot);
    const float sinRot = std::sin(thetaRot);

    // Subtle glowing elliptical ring silhouette guide
    {
        nvgSave(vg);
        nvgTranslate(vg, cx, cy);
        nvgRotate(vg, thetaRot);
        nvgBeginPath(vg);
        nvgEllipse(vg, 0.0f, 0.0f, rMajor, rMinor);
        nvgStrokeColor(vg, withAlpha(ui.accent, pal.isDaylight ? 0.24f : 0.22f));
        nvgStrokeWidth(vg, 1.4f + smoothBeat_ * 1.2f);
        nvgStroke(vg);

        nvgBeginPath(vg);
        nvgEllipse(vg, 0.0f, 0.0f, rMajor * 1.035f, rMinor * 1.38f);
        nvgStrokeColor(vg, withAlpha(ui.textPrimary, pal.isDaylight ? 0.08f : 0.07f));
        nvgStrokeWidth(vg, 0.9f);
        nvgStroke(vg);
        nvgRestore(vg);
    }

    if (doc.lines.empty() || q.activeIndex < 0) {
        if (track) {
            setFontSafe(vg, "sans");
            nvgFontSize(vg, 38.0f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, withAlpha(ui.textPrimary, 0.90f));
            nvgText(vg, cx, cy - 10.0f, truncateUtf8(track->title, 28).c_str(), nullptr);
            nvgFontSize(vg, 18.0f);
            nvgFillColor(vg, withAlpha(ui.textSecondary, 0.72f));
            nvgText(vg, cx, cy + 32.0f, truncateUtf8(track->artist, 32).c_str(), nullptr);
        }
        nvgRestore(vg);
        return;
    }

    const int centerIdx = q.activeIndex;
    const float baseFontSize = 48.0f;
    const float transFontSize = baseFontSize * 0.46f;
    constexpr float kFocusScaleRatio = 0.65f;
    constexpr float kBackFollowRatio = 0.28f;
    constexpr float kBackOrbitFollowRatio = 0.52f;
    constexpr double kEntryLeadSec = 0.34;

    const NVGcolor baseCol = withAlpha(ui.textPrimary, 0.55f);
    const NVGcolor highlightCol = pal.isDaylight
        ? ui.accent
        : mixNvg(toNvg(pal.accent, 1.0f), nvgRGB(255, 255, 255), 0.22f);

    // Precompute active line samples & playback progress for back-orbit follow
    const auto& activeLn = doc.lines[static_cast<std::size_t>(centerIdx)];
    double activeRenderEnd = resolveLineEndSec(doc, centerIdx);
    if (centerIdx + 1 < static_cast<int>(doc.lines.size())) {
        activeRenderEnd = std::max(activeRenderEnd, doc.lines[static_cast<std::size_t>(centerIdx + 1)].startSec - kEntryLeadSec);
    }
    const auto activeSamples = buildCladdaghLineSamples(vg, activeLn, activeRenderEnd, baseFontSize, baseRx);
    const float activeWordOffset = computeCladdaghWordOffset(activeSamples, curSec, activeRenderEnd);
    const float activeLineProg = static_cast<float>(std::clamp(
        (curSec - activeLn.startSec) / std::max(0.25, activeRenderEnd - activeLn.startSec), 0.0, 1.0));
    const float backOrbitFollow = kPi * kBackOrbitFollowRatio * (1.0f - std::pow(1.0f - activeLineProg, 1.35f));

    std::vector<CladdaghDrawItem> drawQueue;
    drawQueue.reserve(128);
    std::vector<StageBloomEmitter> bloomEmitters;
    bloomEmitters.reserve(8);

    // Collect glyphs for previous, active, and next lines around the 3D tilted orbit
    for (int offset = -1; offset <= 1; ++offset) {
        const int lineIdx = centerIdx + offset;
        if (lineIdx < 0 || lineIdx >= static_cast<int>(doc.lines.size())) continue;
        const auto& ln = doc.lines[static_cast<std::size_t>(lineIdx)];
        const auto* para = songProgram_.spanForLine(lineIdx);
        const bool isChorus = para ? para->isChorus : false;

        double ownRenderEnd = resolveLineEndSec(doc, lineIdx);
        if (lineIdx + 1 < static_cast<int>(doc.lines.size())) {
            ownRenderEnd = std::max(ownRenderEnd, doc.lines[static_cast<std::size_t>(lineIdx + 1)].startSec - kEntryLeadSec);
        }

        const auto samples = (lineIdx == centerIdx)
            ? activeSamples
            : buildCladdaghLineSamples(vg, ln, ownRenderEnd, baseFontSize, baseRx);
        if (samples.empty()) continue;

        const float lineDiffFromCenter = std::abs(claddaghLineOff_ - static_cast<float>(lineIdx) * kPi) / kPi;
        const float activeLineFactor = std::max(0.0f, 1.0f - lineDiffFromCenter);
        const bool isUpcoming = (lineIdx > centerIdx);
        const float upcomingEntry = isUpcoming
            ? static_cast<float>(std::clamp((curSec - (ln.startSec - kEntryLeadSec)) / kEntryLeadSec, 0.0, 1.0))
            : 1.0f;

        float wordOffset = computeCladdaghWordOffset(samples, curSec, ownRenderEnd);
        if (lineIdx >= centerIdx) {
            const float backFactor = isUpcoming ? 1.0f : std::clamp(lineDiffFromCenter, 0.0f, 1.0f);
            wordOffset += (activeWordOffset * kBackFollowRatio + backOrbitFollow) * backFactor;
        }

        const float maxVisibleDist = rMajor * 0.48f;

        for (std::size_t i = 0; i < samples.size(); ++i) {
            const auto& item = samples[i];
            if (item.ch == " ") continue;

            const float theta = static_cast<float>(lineIdx) * kPi + item.nominalAngle;
            const float psi = theta - claddaghLineOff_ - wordOffset;
            const float deltaDist = psi * rMajor;
            const float thetaCurve = deltaDist / std::max(1.0f, rMajor);

            const float localCos = std::cos(thetaCurve);
            const float D = (localCos + 1.0f) * 0.5f; // 1 in front, 0 in back
            const float spacingFactor = 0.35f + 0.65f * std::pow(D, 1.2f);

            const float rawX = std::sin(thetaCurve) * rMajor * spacingFactor;
            float rawY = localCos * rMinor;
            if (isChorus) {
                const float stagger = baseFontSize * (0.06f + power * 0.12f);
                rawY += ((i & 1u) == 0u ? 1.0f : -1.0f) * stagger;
            }

            const float sx = cx + (rawX * cosRot - rawY * sinRot);
            const float sy = cy + (rawX * sinRot + rawY * cosRot);

            const float tanX = std::cos(thetaCurve) * rMajor;
            const float tanY = -std::sin(thetaCurve) * rMinor;
            const float rTanX = tanX * cosRot - tanY * sinRot;
            const float rTanY = tanX * sinRot + tanY * cosRot;
            const float tangentDeg = normalizeReadableDeg(std::atan2(rTanY, rTanX) * (180.0f / kPi));
            const float tiltDeg = std::clamp(tangentDeg * (0.4f + 0.6f * D), -38.0f, 38.0f);

            const float distRatio = std::min(1.0f, std::abs(deltaDist) / std::max(1.0f, maxVisibleDist));
            const float F = activeLineFactor * std::pow(1.0f - distRatio, 1.8f);

            // Exact upstream opacity model
            const float distanceOpacity = 0.68f + 0.32f * std::pow(D, 1.9f);
            float finalOpacity = (0.35f + 0.65f * std::pow(D, 1.5f) * (0.35f + 0.65f * F)) * distanceOpacity;
            finalOpacity *= std::clamp(2.0f - lineDiffFromCenter, 0.0f, 1.0f);
            if (lineIdx < centerIdx) {
                finalOpacity *= std::max(0.0f, 1.0f - lineDiffFromCenter);
            }
            if (isUpcoming) {
                finalOpacity *= (0.18f + 0.82f * upcomingEntry);
            }
            if (lineDiffFromCenter > 0.02f) {
                const float prog = std::clamp((lineDiffFromCenter - 0.3f) / 0.6f, 0.0f, 1.0f);
                const float cosThresh = 1.0f - 1.2f * prog;
                if (localCos > cosThresh) {
                    finalOpacity *= std::clamp(1.0f - (localCos - cosThresh) / 0.15f, 0.0f, 1.0f);
                }
            }
            if (finalOpacity <= 0.02f) continue;

            // Camera-flash progressive highlight
            float charProg = 0.0f;
            if (curSec >= item.endSec) {
                charProg = 1.0f;
            } else if (curSec > item.startSec) {
                const double dur = item.endSec - item.startSec;
                charProg = (dur > 0.0) ? static_cast<float>((curSec - item.startSec) / dur) : 1.0f;
            }

            NVGcolor col = baseCol;
            float flashPop = 0.0f;
            if (charProg >= 1.0f) {
                col = withAlpha(highlightCol, 1.0f);
            } else if (charProg > 0.0f) {
                const float snap = std::min(1.0f, charProg * 15.0f);
                col = mixNvg(baseCol, withAlpha(highlightCol, 1.0f), snap);
                if (charProg < 0.4f) {
                    const float u = 1.0f - charProg / 0.4f;
                    flashPop = u * u * 0.65f;
                }
            }

            const float baseGlow = isChorus
                ? (32.0f + power * 22.0f) * std::pow(F, 1.5f)
                : 22.0f * std::pow(F, 2.0f);
            const float glowR = baseGlow * (1.0f + flashPop);
            const float gScale = (0.22f + 0.98f * std::pow(D, 1.5f)) * (1.0f + kFocusScaleRatio * F) * item.scaleFactor;

            CladdaghDrawItem di{};
            di.ch = item.ch;
            di.x = sx;
            di.y = sy;
            di.rotRad = tiltDeg * (kPi / 180.0f);
            di.scale = gScale;
            di.depth = D;
            di.focus = F;
            di.alpha = finalOpacity;
            di.fontSize = baseFontSize;
            di.glowRadius = glowR;
            di.color = col;
            di.isChorus = isChorus;
            di.isTranslation = false;
            drawQueue.push_back(std::move(di));

            // Feed brightest focal glyphs into GPU Dual-Kawase Bloom pass
            if (lineIdx == centerIdx && F > 0.62f && charProg > 0.0f && bloomEmitters.size() < 6) {
                StageBloomEmitter em{};
                em.x = std::clamp(sx / std::max(1.0f, w), 0.05f, 0.95f);
                em.y = std::clamp(sy / std::max(1.0f, h), 0.05f, 0.95f);
                em.rx = 0.045f * (1.0f + flashPop * 0.6f);
                em.ry = 0.075f * (1.0f + flashPop * 0.6f);
                em.r = col.r;
                em.g = col.g;
                em.b = col.b;
                em.intensity = (0.55f + flashPop * 0.75f) * F;
                em.ringMode = 0.0f;
                em.softness = 0.65f;
                bloomEmitters.push_back(em);
            }
        }

        // Ring-aligned translation under active line (upstream #1124 logic)
        if (lineIdx == centerIdx && !ln.translation.empty()) {
            LyricLine fakeTrans{};
            fakeTrans.text = truncateUtf8(ln.translation, 34);
            fakeTrans.startSec = ln.startSec;
            fakeTrans.endSec = ownRenderEnd;
            const auto tSamples = buildCladdaghLineSamples(vg, fakeTrans, ownRenderEnd, transFontSize, baseRx);
            const float gapPx = baseFontSize * 0.62f * (1.0f + kFocusScaleRatio * 0.5f) + transFontSize * 0.8f;
            const float sungGlyphs = activeLineProg * static_cast<float>(tSamples.size());

            for (std::size_t ti = 0; ti < tSamples.size(); ++ti) {
                const auto& ts = tSamples[ti];
                if (ts.ch == " ") continue;
                const float psi = static_cast<float>(lineIdx) * kPi + ts.nominalAngle - claddaghLineOff_ - wordOffset;
                const float thetaCurve = psi;
                const float localCos = std::cos(thetaCurve);
                const float D = (localCos + 1.0f) * 0.5f;
                const float depthScale = 0.22f + 0.98f * std::pow(D, 1.5f);
                const float spacingFactor = 0.35f + 0.65f * std::pow(D, 1.2f);
                const float rawX = std::sin(thetaCurve) * rMajor * spacingFactor;
                const float rawY = localCos * rMinor + gapPx * depthScale;
                const float sx = cx + (rawX * cosRot - rawY * sinRot);
                const float sy = cy + (rawX * sinRot + rawY * cosRot);

                const float tanX = std::cos(thetaCurve) * rMajor;
                const float tanY = -std::sin(thetaCurve) * rMinor;
                const float tangentDeg = normalizeReadableDeg(
                    std::atan2(tanX * sinRot + tanY * cosRot, tanX * cosRot - tanY * sinRot) * (180.0f / kPi));
                const float tiltDeg = std::clamp(tangentDeg * (0.4f + 0.6f * D), -38.0f, 38.0f);

                const float distRatio = std::min(1.0f, std::abs(psi * rMajor) / std::max(1.0f, maxVisibleDist));
                const float F = activeLineFactor * std::pow(1.0f - distRatio, 1.8f);
                const float op = (0.35f + 0.65f * std::pow(D, 1.5f) * (0.35f + 0.65f * F))
                               * (0.68f + 0.32f * std::pow(D, 1.9f)) * 0.82f;
                if (op <= 0.02f) continue;

                const float sung = std::clamp(sungGlyphs - static_cast<float>(ti), 0.0f, 1.0f);
                CladdaghDrawItem di{};
                di.ch = ts.ch;
                di.x = sx;
                di.y = sy;
                di.rotRad = tiltDeg * (kPi / 180.0f);
                di.scale = depthScale * (1.0f + kFocusScaleRatio * 0.32f * F) * ts.scaleFactor;
                di.depth = D - 0.02f; // Slightly behind foreground lyric
                di.focus = F;
                di.alpha = op;
                di.fontSize = transFontSize;
                di.glowRadius = 0.0f;
                di.color = (sung > 0.0f) ? mixNvg(baseCol, highlightCol, sung) : withAlpha(ui.textSecondary, 0.72f);
                di.isChorus = false;
                di.isTranslation = true;
                drawQueue.push_back(std::move(di));
            }
        }
    }

    // Painter's depth sort: back of 3D ring first, front focal glyphs last
    std::sort(drawQueue.begin(), drawQueue.end(), [](const CladdaghDrawItem& a, const CladdaghDrawItem& b) {
        return a.depth < b.depth;
    });

    setFontSafe(vg, "sans");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    for (const auto& di : drawQueue) {
        nvgSave(vg);
        nvgTranslate(vg, di.x, di.y);
        nvgRotate(vg, di.rotRad);
        nvgScale(vg, di.scale, di.scale);
        nvgFontSize(vg, di.fontSize);

        // Soft luminous shadow halo for front-facing active glyphs
        if (di.glowRadius > 2.5f && !di.isTranslation) {
            nvgFontBlur(vg, std::min(12.0f, di.glowRadius * 0.32f));
            nvgFillColor(vg, withAlpha(di.color, di.alpha * (di.isChorus ? 0.65f : 0.42f)));
            nvgText(vg, 0.0f, 0.0f, di.ch.c_str(), nullptr);
            nvgFontBlur(vg, 0.0f);
        }

        // Depth-of-field blur for far back-of-ring glyphs (upstream: 8*(1-D)*(1-0.5*F))
        const float dofBlur = 5.5f * (1.0f - di.depth) * (1.0f - 0.5f * di.focus);
        if (dofBlur > 0.4f) {
            nvgFontBlur(vg, dofBlur);
        }
        nvgFillColor(vg, withAlpha(di.color, di.alpha));
        nvgText(vg, 0.0f, 0.0f, di.ch.c_str(), nullptr);
        if (dofBlur > 0.4f) {
            nvgFontBlur(vg, 0.0f);
        }
        nvgRestore(vg);
    }

    // GPU Dual-Kawase HDR Bloom over the focal highlight glyphs
    if (!bloomEmitters.empty()) {
        glFx_.renderBloomPass(
            vg, 0.0f, 0.0f, w, h,
            bloomEmitters.data(), static_cast<int>(bloomEmitters.size()),
            (pal.isDaylight ? 0.24f : 0.46f) * stageLayerAlpha_,
            0.0020f, pal.isDaylight);
    }

    nvgRestore(vg);
}

// ============================================================================
// 12. Monet (莫奈) — Impressionist Dual-Column Editorial Poster + Lyric Rail
// ============================================================================

void LyricStageRenderer::drawMonet(
    NVGcontext* vg,
    float w,
    float h,
    float dtSec,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    const AudioBands& bands,
    float timeSec,
    int coverHandle,
    const std::optional<Track>& track) {
    (void)dtSec;
    nvgSave(vg);

    const auto ui = makeUiTokens(pal);
    const std::uint32_t seed = songProgram_.songSeed;

    // 1) MonetFloatingDecor: slow-drifting low-opacity botanical & celestial lineart motifs
    {
        const float decorFade = easeOutCubic(std::clamp(monetIntroTimer_ / 1.4f, 0.0f, 1.0f));
        for (int i = 0; i < 9; ++i) {
            const float pxPct = static_cast<float>((i * 127 + 43) % 80 + 10) * 0.01f;
            const float pyPct = static_cast<float>((i * 211 + 17) % 80 + 5) * 0.01f;
            const float size = static_cast<float>(44 + (i * 53) % 36);
            const float dur = static_cast<float>(20 + (i * 71) % 20);
            const float phase = (timeSec + static_cast<float>((i * 41) % 80) * 0.1f) * (kTwoPi / dur);
            const float dir = (i % 2 == 0) ? 1.0f : -1.0f;

            const float gx = w * pxPct + std::sin(phase) * 22.0f * dir;
            const float gy = h * pyPct + std::cos(phase * 0.85f) * 34.0f * dir;
            const float rot = static_cast<float>((i * 97) % 360) * (kPi / 180.0f) + std::sin(phase * 0.7f) * 0.9f * dir;
            const float op = (0.065f + static_cast<float>((i * 31) % 10) * 0.008f) * decorFade;

            nvgSave(vg);
            nvgTranslate(vg, gx, gy);
            nvgRotate(vg, rot);
            if ((i & 1) == 0) {
                drawMonetDecorGlyph(vg, i + static_cast<int>(seed % 5u), size, withAlpha(ui.textSecondary, op));
            } else {
                drawFoliaIcon(vg, pickFoliaIcon(seed, 710 + i), 0.0f, 0.0f, size * 0.44f, withAlpha(ui.textSecondary, op), 1.25f);
            }
            nvgRestore(vg);
        }
    }

    // Two-column centered poster container (max 1140px wide, clean breathing margins)
    const float posterW = std::min(1140.0f, w - 120.0f);
    const float posterX = (w - posterW) * 0.5f;
    const float leftColX = posterX;
    const float leftColW = posterW * 0.58f;

    // Staggered editorial intro transitions (artist -> hairline -> title -> rail -> capsule)
    const float introArtist = easeOutCubic(std::clamp((monetIntroTimer_ - 0.08f) / 0.75f, 0.0f, 1.0f));
    const float introLine   = easeOutCubic(std::clamp((monetIntroTimer_ - 0.24f) / 0.85f, 0.0f, 1.0f));
    const float introTitle  = easeOutCubic(std::clamp((monetIntroTimer_ - 0.18f) / 0.80f, 0.0f, 1.0f));
    const float introRail   = easeOutCubic(std::clamp((monetIntroTimer_ - 0.36f) / 0.85f, 0.0f, 1.0f));
    const float introCover  = easeOutCubic(std::clamp((monetIntroTimer_ - 0.14f) / 0.95f, 0.0f, 1.0f));

    // 2) Left Column Header: Italic Artist -> Vertical Gradient Hairline -> Display Title + Uppercase Album
    float curY = 98.0f;
    const std::string artistTxt = (track && !track->artist.empty()) ? truncateUtf8(track->artist, 34) : std::string("Monet");
    const std::string titleTxt  = (track && !track->title.empty())  ? track->title : std::string("Monet");
    const std::string albumTxt  = (track && !track->album.empty())  ? toUpperAscii(truncateUtf8(track->album, 38)) : std::string("IMPRESSION STAGE");

    // (a) Italic artist
    {
        nvgSave(vg);
        nvgTranslate(vg, leftColX - (1.0f - introArtist) * 26.0f, curY);
        nvgSkewX(vg, -0.17f);
        setFontSafe(vg, "serif");
        nvgFontSize(vg, 20.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFillColor(vg, withAlpha(ui.textPrimary, 0.94f * introArtist));
        nvgText(vg, 0.0f, 0.0f, artistTxt.c_str(), nullptr);
        nvgRestore(vg);
        curY += 30.0f;
    }

    // (b) Vertical gradient hairline (exact VisualizerMonet h-14 w-px)
    {
        const float lineH = 44.0f * introLine;
        if (lineH > 1.0f) {
            NVGpaint grad = nvgLinearGradient(
                vg, leftColX + 1.0f, curY, leftColX + 1.0f, curY + lineH,
                withAlpha(ui.textPrimary, 0.72f * introLine),
                withAlpha(ui.textPrimary, 0.0f));
            nvgBeginPath(vg);
            nvgRoundedRect(vg, leftColX + 1.0f, curY, 1.6f, lineH, 0.8f);
            nvgFillPaint(vg, grad);
            nvgFill(vg);
        }
        curY += 54.0f;
    }

    // (c) Bold 2-line display song title + uppercase album
    {
        nvgSave(vg);
        nvgTranslate(vg, leftColX - (1.0f - introTitle) * 32.0f, curY);
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 36.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        const auto titleLines = wrapTextLines(vg, titleTxt, leftColW - 24.0f, 2);
        const float tlh = 41.0f;
        for (std::size_t r = 0; r < titleLines.size(); ++r) {
            const float ty = static_cast<float>(r) * tlh;
            // Soft ambient title shadow
            nvgFillColor(vg, toNvg(pal.backdrop, 0.34f * introTitle));
            nvgText(vg, 0.0f, ty + 3.0f, titleLines[r].c_str(), nullptr);
            nvgFillColor(vg, withAlpha(ui.textPrimary, 0.98f * introTitle));
            nvgText(vg, 0.0f, ty, titleLines[r].c_str(), nullptr);
        }
        const float albumY = static_cast<float>(titleLines.size()) * tlh + 6.0f;
        nvgFontSize(vg, 13.0f);
        nvgFillColor(vg, withAlpha(ui.textSecondary, 0.84f * introTitle));
        nvgText(vg, 0.0f, albumY, albumTxt.c_str(), nullptr);
        nvgRestore(vg);
        curY += static_cast<float>(titleLines.size()) * tlh + 38.0f;
    }

    // 3) Smooth 5-Line Vertical Lyric Rail (MonetLyricsRail)
    {
        const float railTop = curY + 4.0f;
        const float railBottom = h - 138.0f;
        const float railH = std::max(140.0f, railBottom - railTop);
        const float railMidY = railTop + railH * 0.48f;

        nvgSave(vg);
        nvgIntersectScissor(vg, leftColX - 10.0f, railTop - 12.0f, leftColW + 20.0f, railH + 24.0f);
        nvgTranslate(vg, 0.0f, (1.0f - introRail) * 18.0f);

        if (!doc.lines.empty()) {
            const int anchor = (q.activeIndex >= 0) ? q.activeIndex : 0;
            const float rowStep = 56.0f;
            const int minIdx = std::max(0, anchor - 3);
            const int maxIdx = std::min(static_cast<int>(doc.lines.size()) - 1, anchor + 3);

            for (int idx = minIdx; idx <= maxIdx; ++idx) {
                const auto& ln = doc.lines[static_cast<std::size_t>(idx)];
                const float delta = static_cast<float>(idx) - smoothLinePos_;
                const float absD = std::abs(delta);
                if (absD > 2.85f) continue;

                const bool isActive = (idx == q.activeIndex);
                const float activeWeight = 1.0f - smoothstep01(0.0f, 0.85f, absD);

                // Extra breathing space below the active line when it has a translation
                float extraY = 0.0f;
                if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size()) &&
                    !doc.lines[static_cast<std::size_t>(q.activeIndex)].translation.empty()) {
                    if (delta > 0.25f) extraY = 22.0f * smoothstep01(0.25f, 0.9f, delta);
                }

                const float ly = railMidY + delta * rowStep + extraY;
                const float fontSize = 21.0f + 9.5f * activeWeight;
                const float edgeFade = 1.0f - smoothstep01(1.75f, 2.75f, absD);
                const float baseAlpha = (0.16f + 0.82f * activeWeight) * edgeFade * introRail;
                if (baseAlpha <= 0.02f) continue;

                setFontSafe(vg, "sans");
                nvgFontSize(vg, fontSize);
                nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                const std::string lineTxt = truncateUtf8(ln.text, isActive ? 30 : 34);

                if (isActive) {
                    const double lineEnd = resolveLineEndSec(doc, idx);
                    const float prog = static_cast<float>(std::clamp(
                        (curSec - ln.startSec) / std::max(0.25, lineEnd - ln.startSec), 0.0, 1.0));
                    const float fullW = nvgTextBounds(vg, 0.0f, 0.0f, lineTxt.c_str(), nullptr, nullptr);

                    // Unsung soft layer
                    nvgFillColor(vg, withAlpha(ui.textPrimary, 0.44f * introRail));
                    nvgText(vg, leftColX, ly, lineTxt.c_str(), nullptr);

                    // Luminous swept sung layer
                    nvgSave(vg);
                    nvgIntersectScissor(vg, leftColX - 4.0f, ly - fontSize, fullW * prog + 10.0f, fontSize * 2.0f);
                    nvgFontBlur(vg, 5.5f);
                    nvgFillColor(vg, withAlpha(ui.accent, (pal.isDaylight ? 0.30f : 0.48f) * introRail));
                    nvgText(vg, leftColX, ly, lineTxt.c_str(), nullptr);
                    nvgFontBlur(vg, 0.0f);
                    nvgFillColor(vg, withAlpha(ui.textPrimary, 0.99f * introRail));
                    nvgText(vg, leftColX, ly, lineTxt.c_str(), nullptr);
                    nvgRestore(vg);

                    // Inline translation right underneath active lyric (upstream VisualizerMonet design)
                    if (!ln.translation.empty()) {
                        nvgFontSize(vg, 16.5f);
                        nvgFillColor(vg, withAlpha(ui.textSecondary, 0.86f * activeWeight * introRail));
                        nvgText(vg, leftColX, ly + 28.0f, truncateUtf8(ln.translation, 38).c_str(), nullptr);
                    }
                } else {
                    nvgFillColor(vg, withAlpha(ui.textPrimary, baseAlpha));
                    nvgText(vg, leftColX, ly, lineTxt.c_str(), nullptr);
                }
            }
        }
        nvgRestore(vg);
    }

    // 4) Bottom-Left Editorial Capsule Pill + Subtle Audio Ribbon
    {
        const float capY = h - 116.0f;
        const std::string capTxt = "MONET · IMPRESSION";
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 11.5f);
        const float tw = nvgTextBounds(vg, 0.0f, 0.0f, capTxt.c_str(), nullptr, nullptr);
        const float pillW = tw + 38.0f;
        const float pillH = 28.0f;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, leftColX, capY, pillW, pillH, pillH * 0.5f);
        nvgFillColor(vg, toNvg(pal.backdrop, (pal.isDaylight ? 0.22f : 0.34f) * introRail));
        nvgFill(vg);
        nvgStrokeColor(vg, withAlpha(ui.textPrimary, 0.18f * introRail));
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);

        nvgBeginPath(vg);
        nvgCircle(vg, leftColX + 14.0f, capY + pillH * 0.5f, 4.2f);
        nvgFillColor(vg, withAlpha(ui.accent, 0.95f * introRail));
        nvgFill(vg);

        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, withAlpha(ui.textPrimary, 0.88f * introRail));
        nvgText(vg, leftColX + 25.0f, capY + pillH * 0.5f, capTxt.c_str(), nullptr);

        // Minimalist bottom audio ribbon beside the capsule (stays cleanly above bottom player dock)
        drawSpectrumRibbon(
            vg, leftColX + pillW + 18.0f, capY + 4.0f,
            std::min(260.0f, leftColW - pillW - 28.0f), 20.0f,
            bands, pal, 0.52f * introRail);
    }

    // 5) Right Column: Floating Rounded Portrait Museum Cover Frame (aspect 0.74 + hanger pill)
    {
        const float frameW = std::min(316.0f, posterW * 0.30f);
        const float frameH = frameW / 0.74f; // Exact upstream Monet aspect-[0.74] tall gallery frame
        const float floatY = std::sin(timeSec * 0.85f) * 5.0f;
        const float beatScale = 1.0f + smoothBass_ * 0.018f;
        const float fx = posterX + posterW - frameW - 14.0f + (1.0f - introCover) * 42.0f;
        const float fy = (h - frameH) * 0.47f + floatY;
        const float outerR = 32.0f;
        const float matPad = 6.0f;
        const float innerR = 26.0f;

        nvgSave(vg);
        nvgTranslate(vg, fx + frameW * 0.5f, fy + frameH * 0.5f);
        nvgRotate(vg, (1.0f - introCover) * 0.025f);
        nvgScale(vg, (0.95f + 0.05f * introCover) * beatScale, (0.95f + 0.05f * introCover) * beatScale);
        nvgTranslate(vg, -frameW * 0.5f, -frameH * 0.5f);

        // Multi-layer museum drop shadow (deep backdrop + accent tint)
        NVGpaint sh1 = nvgBoxGradient(
            vg, 4.0f, 18.0f, frameW - 8.0f, frameH, outerR, 48.0f,
            toNvg(pal.backdrop, (pal.isDaylight ? 0.28f : 0.52f) * introCover),
            toNvg(pal.backdrop, 0.0f));
        nvgBeginPath(vg);
        nvgRect(vg, -52.0f, -34.0f, frameW + 104.0f, frameH + 110.0f);
        nvgFillPaint(vg, sh1);
        nvgFill(vg);

        NVGpaint sh2 = nvgBoxGradient(
            vg, 10.0f, 10.0f, frameW - 20.0f, frameH - 12.0f, outerR, 34.0f,
            withAlpha(ui.accent, 0.22f * introCover),
            withAlpha(ui.accent, 0.0f));
        nvgBeginPath(vg);
        nvgRect(vg, -32.0f, -24.0f, frameW + 64.0f, frameH + 72.0f);
        nvgFillPaint(vg, sh2);
        nvgFill(vg);

        // Outer frosted porcelain gallery mat
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0.0f, 0.0f, frameW, frameH, outerR);
        nvgFillColor(vg, toNvg(pal.backdrop, (pal.isDaylight ? 0.24f : 0.30f) * introCover));
        nvgFill(vg);
        nvgStrokeColor(vg, withAlpha(ui.textPrimary, 0.16f * introCover));
        nvgStrokeWidth(vg, 1.2f);
        nvgStroke(vg);

        // Inner portrait art window (center-cropped cover fill)
        const float ix = matPad;
        const float iy = matPad;
        const float iw = frameW - matPad * 2.0f;
        const float ih = frameH - matPad * 2.0f;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, ix, iy, iw, ih, innerR);
        if (coverHandle > 0) {
            // Square cover expanded to cover-fill tall 0.74 portrait smoothly centered
            const float imgSide = ih;
            const float imgX = ix + (iw - imgSide) * 0.5f;
            nvgFillPaint(vg, nvgImagePattern(vg, imgX, iy, imgSide, imgSide, 0.0f, coverHandle, introCover));
            nvgFill(vg);
        } else {
            NVGpaint grad = nvgLinearGradient(
                vg, ix, iy, ix + iw, iy + ih,
                toNvg(pal.orbPrimary, 0.85f * introCover),
                toNvg(pal.orbSecondary, 0.90f * introCover));
            nvgFillPaint(vg, grad);
            nvgFill(vg);

            // Minimalist impressionist emblem inside empty cover frame
            nvgSave(vg);
            nvgTranslate(vg, ix + iw * 0.5f, iy + ih * 0.5f);
            drawMonetDecorGlyph(vg, 0, 72.0f, withAlpha(ui.textPrimary, 0.45f * introCover));
            nvgRestore(vg);
        }

        // Signature top-right Monet hanger pill
        nvgBeginPath(vg);
        nvgRoundedRect(vg, frameW - 30.0f, -14.0f, 10.0f, 38.0f, 5.0f);
        nvgFillColor(vg, toNvg(pal.backdrop, 0.84f * introCover));
        nvgFill(vg);
        nvgStrokeColor(vg, withAlpha(ui.textPrimary, 0.22f * introCover));
        nvgStrokeWidth(vg, 1.2f);
        nvgStroke(vg);

        nvgRestore(vg);
    }

    nvgRestore(vg);
}

// ============================================================================
// 13. Still (静止) — Ultra-Calm Low-Power 3-Line Reading Stage
// ============================================================================

void LyricStageRenderer::drawStill(
    NVGcontext* vg,
    float w,
    float h,
    const LyricDocument& doc,
    const LyricQueryState& q,
    const ThemePalette& pal,
    const std::optional<Track>& track) {
    nvgSave(vg);
    const auto ui = makeUiTokens(pal);

    // Subtle radial vignette matching VisualizerStill.tsx
    {
        const float cx = w * 0.5f;
        const float cy = h * 0.5f;
        const float rad = std::hypot(cx, cy);
        NVGpaint vig = nvgRadialGradient(
            vg, cx, cy, rad * 0.22f, rad,
            nvgRGBA(0, 0, 0, 0),
            nvgRGBA(0, 0, 0, pal.isDaylight ? 42 : 148));
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, 0.0f, w, h);
        nvgFillPaint(vg, vig);
        nvgFill(vg);
    }

    const float cx = w * 0.5f;
    const float cy = h * 0.46f;
    const float maxTextW = std::min(920.0f, w - 140.0f);

    if (doc.lines.empty()) {
        if (track) {
            setFontSafe(vg, "sans");
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFontSize(vg, 38.0f);
            nvgFillColor(vg, withAlpha(ui.textPrimary, 0.92f));
            nvgText(vg, cx, cy - 12.0f, truncateUtf8(track->title, 34).c_str(), nullptr);
            if (!track->artist.empty()) {
                nvgFontSize(vg, 20.0f);
                nvgFillColor(vg, withAlpha(ui.textSecondary, 0.62f));
                nvgText(vg, cx, cy + 32.0f, truncateUtf8(track->artist, 36).c_str(), nullptr);
            }
        }
        nvgRestore(vg);
        return;
    }

    const int effectiveIdx = std::clamp(q.activeIndex >= 0 ? q.activeIndex : 0, 0, static_cast<int>(doc.lines.size()) - 1);

    // Static 3-row composition: prev (-1, 30%), current (0, 100% + 80% translation), next (+1, 30%)
    const std::array<float, 3> rowY = {cy - 146.0f, cy, cy + 146.0f};
    setFontSafe(vg, "sans");
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

    for (int slot = 0; slot < 3; ++slot) {
        const int offset = slot - 1;
        const int idx = effectiveIdx + offset;
        if (idx < 0 || idx >= static_cast<int>(doc.lines.size())) continue;

        const auto& ln = doc.lines[static_cast<std::size_t>(idx)];
        const bool isCurrent = (offset == 0);
        const float fontSize = isCurrent ? 40.0f : 26.0f;
        const float textAlpha = isCurrent ? 1.0f : 0.30f;

        nvgFontSize(vg, fontSize);
        const auto wrapped = wrapTextLines(vg, ln.text, maxTextW, isCurrent ? 2 : 1);
        const float lh = fontSize * 1.24f;
        const float startY = rowY[static_cast<std::size_t>(slot)] - (static_cast<float>(wrapped.size() - 1) * lh) * 0.5f;

        for (std::size_t r = 0; r < wrapped.size(); ++r) {
            const float ly = startY + static_cast<float>(r) * lh;
            // Delicate readability shadow
            nvgFillColor(vg, nvgRGBA(0, 0, 0, static_cast<int>((pal.isDaylight ? 26.0f : 110.0f) * textAlpha)));
            nvgText(vg, cx, ly + 2.0f, wrapped[r].c_str(), nullptr);
            nvgFillColor(vg, withAlpha(ui.textPrimary, textAlpha));
            nvgText(vg, cx, ly, wrapped[r].c_str(), nullptr);
        }

        if (!ln.translation.empty()) {
            const float transY = startY + static_cast<float>(wrapped.size()) * lh + (isCurrent ? 6.0f : 2.0f);
            const float transSize = isCurrent ? 21.0f : 16.5f;
            const float transAlpha = isCurrent ? 0.80f : 0.28f;
            nvgFontSize(vg, transSize);
            nvgFillColor(vg, withAlpha(ui.textSecondary, transAlpha));
            nvgText(vg, cx, transY, truncateUtf8(ln.translation, 46).c_str(), nullptr);
        }
    }

    nvgRestore(vg);
}

} // namespace folia::app
