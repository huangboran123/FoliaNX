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

RgbColor mixRgb(const RgbColor& a, const RgbColor& b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

float rec709Luma(const RgbColor& c) {
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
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

float smoothstep01(float a, float b, float x) {
    if (std::abs(b - a) < 1e-6f) return (x >= b) ? 1.0f : 0.0f;
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float easeOutCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float u = 1.0f - t;
    return 1.0f - u * u * u;
}

float easeOutQuart(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float u = 1.0f - t;
    return 1.0f - u * u * u * u;
}

std::string truncateUtf8(const std::string& s, std::size_t maxChars) {
    const auto cps = splitUtf8Codepoints(s);
    if (cps.size() <= maxChars) return s;
    std::string out;
    for (std::size_t i = 0; i < maxChars; ++i) out += cps[i];
    out += "...";
    return out;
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

std::vector<std::string> wrapTextLines(NVGcontext* vg, const std::string& text, float maxWidth, int maxLines) {
    std::vector<std::string> out;
    if (text.empty() || maxLines <= 0) return out;
    if (nvgTextBounds(vg, 0.0f, 0.0f, text.c_str(), nullptr, nullptr) <= maxWidth || maxLines == 1) {
        out.push_back(text);
        return out;
    }
    const auto cps = splitUtf8Codepoints(text);
    std::string cur;
    for (std::size_t i = 0; i < cps.size(); ++i) {
        const std::string cand = cur + cps[i];
        if (nvgTextBounds(vg, 0.0f, 0.0f, cand.c_str(), nullptr, nullptr) > maxWidth && !cur.empty()) {
            out.push_back(cur);
            if (static_cast<int>(out.size()) >= maxLines - 1) {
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
            cur = (cps[i] == " ") ? std::string() : cps[i];
        } else {
            cur = cand;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

// Helper: draw clipped diagonal screentone hatch lines inside a rectangle (Tempera hatch vocabulary)
void drawDiagonalHatchRect(
    NVGcontext* vg,
    float x,
    float y,
    float w,
    float h,
    float spacing,
    NVGcolor col,
    float strokeW = 1.2f) {
    if (w <= 4.0f || h <= 4.0f || col.a <= 0.01f) return;
    nvgSave(vg);
    nvgIntersectScissor(vg, x, y, w, h);
    nvgBeginPath(vg);
    const float span = w + h;
    for (float d = -h; d < span; d += std::max(6.0f, spacing)) {
        nvgMoveTo(vg, x + d, y);
        nvgLineTo(vg, x + d - h, y + h);
    }
    nvgStrokeColor(vg, col);
    nvgStrokeWidth(vg, strokeW);
    nvgStroke(vg);
    nvgRestore(vg);
}

// Exact upstream dioramaBeatRipples.ts lyric hop formula
float resolveDioramaLyricHop(float beat, float downbeat) {
    return std::min(0.80f, std::max(0.0f, beat) * 0.25f + std::max(0.0f, downbeat) * 0.40f);
}

float resolveDioramaClusterPulse(float beat, float downbeat) {
    return std::min(1.55f, 1.0f + std::max(0.0f, beat) * 0.20f + std::max(0.0f, downbeat) * 0.28f);
}

} // namespace

// ============================================================================
// 14. Sonnet (商籁) — Modern Magazine MG PV + Lens Distortion/Dispersion + Glitch Tear
// ============================================================================

void LyricStageRenderer::drawSonnet(
    NVGcontext* vg,
    float w,
    float h,
    float dtSec,
    const LyricDocument& doc,
    const LyricQueryState& q,
    double curSec,
    const ThemePalette& pal,
    float timeSec,
    const std::optional<Track>& track,
    unsigned int bgTexId) {
    (void)dtSec;
    (void)curSec;
    nvgSave(vg);

    const auto ui = makeUiTokens(pal);
    const std::uint32_t seed = songProgram_.songSeed;
    const auto* para = (q.activeIndex >= 0) ? songProgram_.spanForLine(q.activeIndex) : nullptr;
    const bool isChorus = para ? para->isChorus : false;
    const float shotEnergy = para ? para->shot.energyLevel : 0.55f;

    // 1) Real GPU Sonnet Barrel Lens Distortion + RGB Chromatic Dispersion over live backdrop
    if (bgTexId != 0) {
        const float lensDist = 0.28f + smoothBeat_ * 0.24f + smoothDownbeat_ * 0.22f + (isChorus ? 0.14f : 0.0f);
        const float lensDisp = 0.36f + smoothBeat_ * 0.45f + smoothDownbeat_ * 0.55f;
        glFx_.renderLensDistortionPass(vg, 0.0f, 0.0f, w, h, bgTexId, lensDist, lensDisp, 0.86f * stageLayerAlpha_);

        // Monochrome-safe horizontal slice/tear on downbeat impact or fresh line cut (sonnetGlitchFilter.ts)
        if (sonnetGlitchAmt_ > 0.025f) {
            const float tearSeed = std::floor(timeSec * 24.0f);
            glFx_.renderGlitchTearPass(
                vg, 0.0f, 0.0f, w, h, bgTexId,
                sonnetGlitchAmt_, tearSeed, std::min(0.85f, sonnetGlitchAmt_ * 1.15f) * stageLayerAlpha_);
        }
    }

    // Apply Sonnet beat-punch camera zoom & alternating micro-tilt (exact sonnetBeatFx.ts)
    nvgSave(vg);
    nvgTranslate(vg, w * 0.5f, h * 0.5f);
    nvgRotate(vg, sonnetBeatRot_);
    nvgScale(vg, sonnetBeatZoom_, sonnetBeatZoom_);
    nvgTranslate(vg, -w * 0.5f, -h * 0.5f);

    // 2) Modern Motion-Graphics Frame Decor + Treble-Reactive Architectural Lines (lineBaseAlpha 0.78 -> 1.0)
    const float lineAlpha = (0.28f + 0.24f * sonnetTrebleLift_) * (pal.isDaylight ? 0.90f : 1.0f);
    const NVGcolor ruleCol = withAlpha(ui.textPrimary, lineAlpha);
    const NVGcolor accentCol = withAlpha(ui.accent, 0.75f + 0.22f * sonnetTrebleLift_);

    // Swiss viewfinder margin rails + corner brackets
    const float padX = 56.0f;
    const float padY = 58.0f;
    const float brk = 24.0f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, padX, padY + brk); nvgLineTo(vg, padX, padY); nvgLineTo(vg, padX + brk, padY);
    nvgMoveTo(vg, w - padX - brk, padY); nvgLineTo(vg, w - padX, padY); nvgLineTo(vg, w - padX, padY + brk);
    nvgMoveTo(vg, padX, h - padY - brk); nvgLineTo(vg, padX, h - padY); nvgLineTo(vg, padX + brk, h - padY);
    nvgMoveTo(vg, w - padX - brk, h - padY); nvgLineTo(vg, w - padX, h - padY); nvgLineTo(vg, w - padX, h - padY - brk);
    nvgStrokeColor(vg, ruleCol);
    nvgStrokeWidth(vg, 1.4f);
    nvgStroke(vg);

    // Rotating geometric MG orbit rings & crosshair behind focal shot
    const int shotVariant = (q.activeIndex >= 0) ? ((q.activeIndex + static_cast<int>(seed % 3u)) % 3) : 0;
    const float mgCx = (shotVariant == 0) ? (w * 0.5f) : ((shotVariant == 1) ? (w * 0.72f) : (w * 0.28f));
    const float mgCy = h * 0.48f;
    {
        nvgSave(vg);
        nvgTranslate(vg, mgCx, mgCy);
        nvgRotate(vg, timeSec * 0.18f + static_cast<float>(shotVariant) * 0.7f);
        const float ringR = (145.0f + 22.0f * shotEnergy) * (1.0f + smoothBeat_ * 0.06f);
        nvgBeginPath(vg);
        nvgCircle(vg, 0.0f, 0.0f, ringR);
        nvgStrokeColor(vg, withAlpha(ui.accent, 0.26f + 0.18f * sonnetTrebleLift_));
        nvgStrokeWidth(vg, 1.3f);
        nvgStroke(vg);

        // Segmented outer MG arc
        for (int a = 0; a < 4; ++a) {
            const float a0 = static_cast<float>(a) * (kPi * 0.5f) + 0.14f;
            nvgBeginPath(vg);
            nvgArc(vg, 0.0f, 0.0f, ringR + 18.0f, a0, a0 + 0.65f, NVG_CW);
            nvgStrokeColor(vg, ruleCol);
            nvgStrokeWidth(vg, 2.0f);
            nvgStroke(vg);
        }
        nvgRestore(vg);
    }

    // Pop-in vector icon emblem badge (upstream sonnetBeatFx iconPop on lyric onsets)
    {
        const float iconScale = 1.0f + sonnetIconPop_ * 0.40f;
        const float ix = (shotVariant == 1) ? (w * 0.74f) : ((shotVariant == 2) ? (w * 0.26f) : (w * 0.50f));
        const float iy = (shotVariant == 0) ? (h * 0.24f) : (h * 0.48f);
        drawFoliaIcon(
            vg, pickFoliaIcon(seed, 800 + std::max(0, q.activeIndex)),
            ix, iy, 22.0f * iconScale, accentCol, 1.8f, std::sin(timeSec * 1.2f) * 0.12f);
    }

    // 3) Asymmetric Magazine Kinetic Typography
    std::vector<StageBloomEmitter> bloomEmitters;
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
        const double lineEnd = resolveLineEndSec(doc, q.activeIndex);
        const float enterE = easeOutQuart(std::clamp(lineEnterTimer_ / 0.36f, 0.0f, 1.0f));

        // Editorial shot alignment rotates cleanly across Center / Left-Heavy / Right-Heavy
        int align = NVG_ALIGN_CENTER;
        float anchorX = w * 0.5f;
        float maxW = w * 0.74f;
        if (shotVariant == 1) {
            align = NVG_ALIGN_LEFT;
            anchorX = 112.0f;
            maxW = w * 0.54f;
        } else if (shotVariant == 2) {
            align = NVG_ALIGN_RIGHT;
            anchorX = w - 112.0f;
            maxW = w * 0.54f;
        }

        const float slideX = (1.0f - enterE) * ((shotVariant == 2) ? 38.0f : -38.0f);
        const float fontSize = isChorus ? 50.0f : 42.0f;
        setFontSafe(vg, "sans");
        nvgFontSize(vg, fontSize);
        const auto wrapped = wrapTextLines(vg, line.text, maxW, 2);
        const float lh = fontSize * 1.24f;
        const float baseY = h * 0.49f - (static_cast<float>(wrapped.size() - 1) * lh) * 0.5f;

        // Shot number + editorial bar above headline
        {
            char tag[40];
            std::snprintf(tag, sizeof(tag), "SONNET // %02d", q.activeIndex + 1);
            nvgFontSize(vg, 12.5f);
            nvgTextAlign(vg, align | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, accentCol);
            nvgText(vg, anchorX + slideX * 0.5f, baseY - fontSize * 0.82f, tag, nullptr);

            const float barLen = 74.0f * enterE;
            const float bx = (align == NVG_ALIGN_LEFT) ? anchorX : ((align == NVG_ALIGN_RIGHT) ? (anchorX - barLen) : (anchorX - barLen * 0.5f));
            nvgBeginPath(vg);
            nvgRoundedRect(vg, bx, baseY - fontSize * 0.64f, barLen, 3.0f, 1.5f);
            nvgFillColor(vg, accentCol);
            nvgFill(vg);
        }

        const float prog = static_cast<float>(std::clamp(
            (curSec - line.startSec) / std::max(0.25, lineEnd - line.startSec), 0.0, 1.0));
        nvgFontSize(vg, fontSize);
        nvgTextAlign(vg, align | NVG_ALIGN_MIDDLE);
        for (std::size_t r = 0; r < wrapped.size(); ++r) {
            const float ly = baseY + static_cast<float>(r) * lh;
            const float tx = anchorX + slideX;

            // Chromatic RGB split ghost on strong downbeat punches
            if (smoothDownbeat_ > 0.14f) {
                const float split = 4.5f * smoothDownbeat_;
                nvgFillColor(vg, nvgRGBAf(1.0f, 0.25f, 0.42f, 0.45f * smoothDownbeat_ * enterE));
                nvgText(vg, tx - split, ly, wrapped[r].c_str(), nullptr);
                nvgFillColor(vg, nvgRGBAf(0.22f, 0.85f, 1.0f, 0.45f * smoothDownbeat_ * enterE));
                nvgText(vg, tx + split, ly, wrapped[r].c_str(), nullptr);
            }

            // Crisp editorial ink
            nvgFillColor(vg, withAlpha(ui.textPrimary, (0.94f + 0.06f * prog) * enterE));
            nvgText(vg, tx, ly, wrapped[r].c_str(), nullptr);
        }

        if (!line.translation.empty()) {
            nvgFontSize(vg, 18.0f);
            nvgTextAlign(vg, align | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, withAlpha(ui.textSecondary, 0.86f * enterE));
            nvgText(vg, anchorX + slideX * 0.6f, baseY + static_cast<float>(wrapped.size()) * lh + 14.0f,
                    truncateUtf8(line.translation, 40).c_str(), nullptr);
        }

        StageBloomEmitter em{};
        em.x = std::clamp(anchorX / std::max(1.0f, w), 0.15f, 0.85f);
        em.y = 0.49f;
        em.rx = 0.28f;
        em.ry = 0.09f;
        em.r = ui.accent.r;
        em.g = ui.accent.g;
        em.b = ui.accent.b;
        em.intensity = 0.36f + smoothDownbeat_ * 0.70f;
        em.softness = 0.72f;
        bloomEmitters.push_back(em);
    } else if (track) {
        setFontSafe(vg, "sans");
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 42.0f);
        nvgFillColor(vg, withAlpha(ui.textPrimary, 0.94f));
        nvgText(vg, w * 0.5f, h * 0.47f, truncateUtf8(track->title, 28).c_str(), nullptr);
        nvgFontSize(vg, 17.0f);
        nvgFillColor(vg, accentCol);
        nvgText(vg, w * 0.5f, h * 0.47f + 40.0f, truncateUtf8(track->artist, 32).c_str(), nullptr);
    }

    nvgRestore(vg);

    if (!bloomEmitters.empty()) {
        glFx_.renderBloomPass(
            vg, 0.0f, 0.0f, w, h,
            bloomEmitters.data(), static_cast<int>(bloomEmitters.size()),
            (0.28f + smoothDownbeat_ * 0.36f) * stageLayerAlpha_, 0.0030f, pal.isDaylight);
    }

    nvgRestore(vg);
}

// ============================================================================
// 15. Tempera (凝彩) — Multi-Family Screentone Collage + Brutalist Mass + Contrast Inversion
// ============================================================================

void LyricStageRenderer::drawTempera(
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
    (void)curSec;
    nvgSave(vg);

    const std::uint32_t seed = songProgram_.songSeed;
    const int lineIdx = std::max(0, q.activeIndex);
    const std::uint32_t shotSeed = seed ^ static_cast<std::uint32_t>((lineIdx + 1) * 2654435761u);
    const auto* para = (q.activeIndex >= 0) ? songProgram_.spanForLine(q.activeIndex) : nullptr;
    const bool isChorus = para ? para->isChorus : false;

    // 1) Tempera stepped luminance palette (paper -> tone1 -> tone2 -> tone3 -> ink + accent)
    RgbColor paper = pal.isDaylight
        ? mixRgb(pal.backdrop, {0.95f, 0.94f, 0.91f}, 0.48f)
        : mixRgb(pal.backdrop, {0.06f, 0.07f, 0.10f}, 0.35f);
    RgbColor ink = pal.textPrimary;
    if (std::abs(rec709Luma(ink) - rec709Luma(paper)) < 0.38f) {
        ink = (rec709Luma(paper) > 0.5f) ? RgbColor{0.08f, 0.08f, 0.10f} : RgbColor{0.96f, 0.95f, 0.92f};
    }
    const RgbColor tone1 = mixRgb(paper, ink, 0.16f);
    const RgbColor tone2 = mixRgb(mixRgb(paper, ink, 0.36f), pal.orbPrimary, 0.32f);
    const RgbColor tone3 = mixRgb(mixRgb(paper, ink, 0.64f), pal.orbSecondary, 0.32f);
    const RgbColor accent = pal.accent;

    // Choose one of 6 upstream Tempera composition families deterministically per shot
    const int family = (para && para->kind == ParagraphKind::Breath)
        ? 5 // Monogatari blank intertitle card for dramatic quiet breaths!
        : static_cast<int>((shotSeed >> 4) % 6u);
    const float enterE = easeOutQuart(std::clamp(lineEnterTimer_ / 0.40f, 0.0f, 1.0f));

    // Track whether the center lyric area sits over dark/light surface for authentic contrast inversion
    bool centerIsInvertedBlock = false;
    float splitLineX = w * 0.5f;
    bool hasVerticalContrastSeam = false;

    // 2) Render Composition Family
    if (family == 5) {
        // Family 6: Monogatari-Blank Intertitle (full-bleed saturated matte card, zero clutter!)
        const bool useAccentCard = (shotSeed & 1u) != 0u;
        const RgbColor cardBg = useAccentCard ? mixRgb(accent, tone3, 0.25f) : ink;
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, 0.0f, w, h);
        nvgFillColor(vg, toNvg(cardBg, 0.96f));
        nvgFill(vg);
        centerIsInvertedBlock = true;
    } else {
        // Base full-bleed matte tone1 paper
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, 0.0f, w, h);
        nvgFillColor(vg, toNvg(paper, 0.95f));
        nvgFill(vg);

        if (family == 0) {
            // Family 1: Split Diagonal Band + Screentone Hatch + Hard Ink Seam
            const float slide = (1.0f - enterE) * 180.0f;
            const float xTop = w * (0.42f + (hashUnitFloat(shotSeed, 1) - 0.5f) * 0.14f) - slide;
            const float xBot = w * (0.58f + (hashUnitFloat(shotSeed, 2) - 0.5f) * 0.14f) - slide;
            splitLineX = (xTop + xBot) * 0.5f;
            hasVerticalContrastSeam = true;

            nvgBeginPath(vg);
            nvgMoveTo(vg, 0.0f, 0.0f);
            nvgLineTo(vg, xTop, 0.0f);
            nvgLineTo(vg, xBot, h);
            nvgLineTo(vg, 0.0f, h);
            nvgClosePath(vg);
            nvgFillColor(vg, toNvg(tone3, 0.94f));
            nvgFill(vg);

            // Second stepped tone2 accent band
            nvgBeginPath(vg);
            nvgMoveTo(vg, xTop, 0.0f);
            nvgLineTo(vg, xTop + 128.0f, 0.0f);
            nvgLineTo(vg, xBot + 128.0f, h);
            nvgLineTo(vg, xBot, h);
            nvgClosePath(vg);
            nvgFillColor(vg, toNvg(tone2, 0.72f));
            nvgFill(vg);

            drawDiagonalHatchRect(vg, xTop + 14.0f, 0.0f, 160.0f, h, 12.0f, toNvg(ink, 0.24f), 1.3f);

            // Crisp 2.4px hard ink seam
            nvgBeginPath(vg);
            nvgMoveTo(vg, xTop, 0.0f);
            nvgLineTo(vg, xBot, h);
            nvgStrokeColor(vg, toNvg(ink, 0.82f));
            nvgStrokeWidth(vg, 2.4f);
            nvgStroke(vg);
        } else if (family == 1) {
            // Family 2: Cinema-Shot Letterbox Window (wide cinema matte + bold center frame)
            const float barH = h * (0.21f + 0.03f * (1.0f - enterE));
            nvgBeginPath(vg);
            nvgRect(vg, 0.0f, 0.0f, w, barH);
            nvgRect(vg, 0.0f, h - barH, w, barH);
            nvgFillColor(vg, toNvg(ink, 0.92f));
            nvgFill(vg);

            nvgBeginPath(vg);
            nvgRect(vg, 64.0f, barH + 18.0f, w - 128.0f, h - barH * 2.0f - 36.0f);
            nvgFillColor(vg, toNvg(tone1, 0.86f));
            nvgFill(vg);
            nvgStrokeColor(vg, toNvg(ink, 0.78f));
            nvgStrokeWidth(vg, 2.0f);
            nvgStroke(vg);
            drawDiagonalHatchRect(vg, 64.0f, barH + 18.0f, 120.0f, h - barH * 2.0f - 36.0f, 11.0f, toNvg(accent, 0.26f), 1.2f);
        } else if (family == 2) {
            // Family 3: Brutalist Monolith Apex-Mass bleeding off frame edge
            const float lift = (1.0f - enterE) * 140.0f;
            const float apexX = w * (0.50f + (hashUnitFloat(shotSeed, 3) - 0.5f) * 0.22f);
            const float apexY = h * 0.26f + lift;
            nvgBeginPath(vg);
            nvgMoveTo(vg, apexX, apexY);
            nvgLineTo(vg, w + 90.0f, h + 40.0f);
            nvgLineTo(vg, -90.0f, h + 40.0f);
            nvgClosePath(vg);
            nvgFillColor(vg, toNvg(ink, 0.90f));
            nvgFill(vg);

            // Thin architectural measurement lines crossing full canvas
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0.0f, apexY);
            nvgLineTo(vg, w, apexY);
            nvgMoveTo(vg, apexX, 0.0f);
            nvgLineTo(vg, apexX, h);
            nvgStrokeColor(vg, toNvg(ink, 0.42f));
            nvgStrokeWidth(vg, 1.1f);
            nvgStroke(vg);

            drawDiagonalHatchRect(vg, apexX, apexY, w - apexX, h - apexY, 13.0f, toNvg(paper, 0.16f), 1.1f);
            centerIsInvertedBlock = true;
        } else if (family == 3) {
            // Family 4: Charm Rounded Sticker Plate + Drifting Bubbles & Icons
            const float pw = w * 0.68f * (0.92f + 0.08f * enterE);
            const float ph = h * 0.44f * (0.92f + 0.08f * enterE);
            const float px = (w - pw) * 0.5f;
            const float py = (h - ph) * 0.49f;

            // Offset solid drop plate
            nvgBeginPath(vg);
            nvgRoundedRect(vg, px + 14.0f, py + 14.0f, pw, ph, 42.0f);
            nvgFillColor(vg, toNvg(ink, 0.85f));
            nvgFill(vg);

            // Main charm plate
            nvgBeginPath(vg);
            nvgRoundedRect(vg, px, py, pw, ph, 42.0f);
            nvgFillColor(vg, toNvg(tone2, 0.94f));
            nvgFill(vg);
            nvgStrokeColor(vg, toNvg(ink, 0.88f));
            nvgStrokeWidth(vg, 2.4f);
            nvgStroke(vg);

            // Floating ink-outlined charm bubbles
            for (int b = 0; b < 7; ++b) {
                const float bx = w * (0.08f + hashUnitFloat(shotSeed, 30 + b) * 0.84f);
                const float by = h * (0.12f + hashUnitFloat(shotSeed, 40 + b) * 0.76f) + std::sin(timeSec * 1.4f + static_cast<float>(b)) * 8.0f;
                const float br = 12.0f + hashUnitFloat(shotSeed, 50 + b) * 20.0f;
                nvgBeginPath(vg);
                nvgCircle(vg, bx, by, br);
                nvgFillColor(vg, toNvg((b & 1) ? accent : tone1, 0.68f));
                nvgFill(vg);
                nvgStrokeColor(vg, toNvg(ink, 0.72f));
                nvgStrokeWidth(vg, 1.8f);
                nvgStroke(vg);
            }
        } else {
            // Family 5: Signal Aperture Reticle + Focal Contrast Block
            const float rOut = std::min(w, h) * 0.36f;
            nvgBeginPath(vg);
            nvgCircle(vg, w * 0.5f, h * 0.5f, rOut);
            nvgFillColor(vg, toNvg(tone3, 0.90f));
            nvgFill(vg);
            nvgStrokeColor(vg, toNvg(ink, 0.82f));
            nvgStrokeWidth(vg, 2.2f);
            nvgStroke(vg);

            // Crosshair + graduated perimeter ticks
            nvgBeginPath(vg);
            nvgMoveTo(vg, w * 0.5f - rOut - 46.0f, h * 0.5f);
            nvgLineTo(vg, w * 0.5f + rOut + 46.0f, h * 0.5f);
            nvgMoveTo(vg, w * 0.5f, h * 0.5f - rOut - 34.0f);
            nvgLineTo(vg, w * 0.5f, h * 0.5f + rOut + 34.0f);
            nvgStrokeColor(vg, toNvg(ink, 0.45f));
            nvgStrokeWidth(vg, 1.3f);
            nvgStroke(vg);

            for (int t = 0; t < 24; ++t) {
                const float ang = static_cast<float>(t) * (kTwoPi / 24.0f) + timeSec * 0.10f;
                const float r0 = rOut + 10.0f;
                const float r1 = rOut + ((t % 3 == 0) ? 24.0f : 16.0f);
                nvgBeginPath(vg);
                nvgMoveTo(vg, w * 0.5f + std::cos(ang) * r0, h * 0.5f + std::sin(ang) * r0);
                nvgLineTo(vg, w * 0.5f + std::cos(ang) * r1, h * 0.5f + std::sin(ang) * r1);
                nvgStrokeColor(vg, toNvg(ink, 0.55f));
                nvgStrokeWidth(vg, 1.5f);
                nvgStroke(vg);
            }
            centerIsInvertedBlock = true;
        }
    }

    // 3) Beat-driven 「墨染奥行」 Ink Splash Flash (temperaInkFlash.ts)
    if (temperaInkAge_ >= 0.0f && temperaInkAge_ < 0.48f && family != 5) {
        const float u = temperaInkAge_ / 0.48f;
        const float rad = (90.0f + 290.0f * easeOutCubic(u)) * (0.75f + 0.5f * temperaInkStrength_);
        const float a = (1.0f - smoothstep01(0.15f, 1.0f, u)) * 0.42f * temperaInkStrength_;
        const float ix = temperaInkX_ * w;
        const float iy = temperaInkY_ * h;
        NVGpaint splat = nvgRadialGradient(
            vg, ix, iy, rad * 0.12f, rad,
            toNvg(accent, a),
            toNvg(accent, 0.0f));
        nvgBeginPath(vg);
        nvgCircle(vg, ix, iy, rad);
        nvgFillPaint(vg, splat);
        nvgFill(vg);
    }

    // 4) Collage Typography with Per-Word Directional Enter + Hero Scale + Contrast Inversion
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
        const double lineEnd = resolveLineEndSec(doc, q.activeIndex);
        const auto units = buildCjkSemanticUnits(line, 7);
        const float baseFont = isChorus ? 44.0f : 38.0f;

        // Measure semantic units with hero 1.38x / companion 0.84x scale hierarchy (temperaLayout.ts)
        std::vector<float> uFont(units.size(), baseFont);
        std::vector<float> uWidth(units.size(), 0.0f);
        float totalW = 0.0f;
        setFontSafe(vg, "sans");
        for (std::size_t i = 0; i < units.size(); ++i) {
            uFont[i] = units[i].isKeyword ? (baseFont * 1.38f) : (baseFont * 0.86f);
            nvgFontSize(vg, uFont[i]);
            uWidth[i] = nvgTextBounds(vg, 0.0f, 0.0f, units[i].text.c_str(), nullptr, nullptr);
            totalW += uWidth[i];
        }
        const float scaleFit = (totalW > w * 0.78f && totalW > 1.0f) ? ((w * 0.78f) / totalW) : 1.0f;
        const float gapPx = 8.0f * scaleFit;
        const float fittedW = totalW * scaleFit + gapPx * static_cast<float>(std::max<std::size_t>(1, units.size()) - 1);

        // Gentle center-outward release expansion after line settles (tempera README release rule)
        const double lineDur = std::max(0.4, lineEnd - line.startSec);
        const float releaseFrac = static_cast<float>(std::clamp((curSec - line.startSec) / lineDur, 0.0, 1.0));
        const float releaseExpand = 1.0f + 0.055f * smoothstep01(0.45f, 1.0f, releaseFrac);

        float cursorX = w * 0.5f - (fittedW * 0.5f) * releaseExpand;
        const float centerY = h * 0.49f;

        for (std::size_t i = 0; i < units.size(); ++i) {
            const auto& u = units[i];
            const float fsz = uFont[i] * scaleFit;
            const float uw = uWidth[i] * scaleFit;
            const float wx = cursorX + uw * 0.5f;

            // Per-word staggered directional enter vector (7 enter variants)
            const float wordDelay = static_cast<float>(i) * 0.055f;
            const float wEnter = easeOutQuart(std::clamp((lineEnterTimer_ - wordDelay) / 0.32f, 0.0f, 1.0f));
            const int dirKind = static_cast<int>((shotSeed + i * 3u) % 4u);
            const float dx = (1.0f - wEnter) * ((dirKind == 0) ? -32.0f : (dirKind == 1 ? 32.0f : 0.0f));
            const float dy = (1.0f - wEnter) * ((dirKind == 2) ? -28.0f : (dirKind == 3 ? 28.0f : 0.0f));

            const double uStart = (u.endSec > u.startSec)
                ? u.startSec
                : (line.startSec + lineDur * static_cast<double>(i) / static_cast<double>(units.size()));
            const double uEnd = (u.endSec > u.startSec)
                ? u.endSec
                : (line.startSec + lineDur * static_cast<double>(i + 1) / static_cast<double>(units.size()));
            const bool isCurrent = (curSec >= uStart && curSec <= uEnd + 0.12);
            const float curPop = isCurrent ? 1.06f : 1.0f;

            // Contrast-maximizing per-word color inversion (exact temperaDifferenceFilter.ts law!)
            bool onDarkSurface = centerIsInvertedBlock;
            if (hasVerticalContrastSeam) {
                onDarkSurface = (wx < splitLineX);
            }
            const RgbColor fgCol = u.isKeyword
                ? accent
                : (onDarkSurface ? paper : ink);
            const RgbColor echoCol = onDarkSurface ? tone2 : tone3;

            nvgSave(vg);
            nvgTranslate(vg, wx + dx, centerY + dy);
            nvgScale(vg, curPop, curPop);
            nvgFontSize(vg, fsz);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

            // 2-layer offset registration motion echo while entering
            if (wEnter < 0.96f) {
                nvgFillColor(vg, toNvg(echoCol, (1.0f - wEnter) * 0.42f));
                nvgText(vg, dx * 0.35f, dy * 0.35f, u.text.c_str(), nullptr);
            }

            // Crisp overprint text
            nvgFillColor(vg, toNvg(fgCol, (0.25f + 0.75f * wEnter)));
            nvgText(vg, 0.0f, 0.0f, u.text.c_str(), nullptr);
            nvgRestore(vg);

            cursorX += (uw + gapPx) * releaseExpand;
        }

        if (!line.translation.empty()) {
            nvgFontSize(vg, 18.0f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            const RgbColor subCol = centerIsInvertedBlock ? paper : ink;
            nvgFillColor(vg, toNvg(subCol, 0.76f * enterE));
            nvgText(vg, w * 0.5f, h * 0.66f, truncateUtf8(line.translation, 42).c_str(), nullptr);
        }
    } else if (track) {
        setFontSafe(vg, "sans");
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 44.0f);
        nvgFillColor(vg, toNvg(centerIsInvertedBlock ? paper : ink, 0.96f));
        nvgText(vg, w * 0.5f, h * 0.48f, truncateUtf8(track->title, 26).c_str(), nullptr);
        nvgFontSize(vg, 17.0f);
        nvgFillColor(vg, toNvg(accent, 0.94f));
        nvgText(vg, w * 0.5f, h * 0.48f + 42.0f, truncateUtf8(track->artist, 30).c_str(), nullptr);
    }

    nvgRestore(vg);
}

// ============================================================================
// 16. Diorama (镜台) — 3D Perspective Water-Mirror Space + Particle Corridor + Beat Hop
// ============================================================================

void LyricStageRenderer::drawDiorama(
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
    (void)curSec;
    nvgSave(vg);

    const auto ui = makeUiTokens(pal);
    const std::uint32_t seed = songProgram_.songSeed;
    const float horizonFrac = 0.57f;
    const float horizonY = h * horizonFrac;

    // 1) Render 3D perspective water-mirror floor + grid + 6 live beat ripples via GPU shader
    DioramaWaterParams wp{};
    wp.timeSec = timeSec;
    wp.horizonY = horizonFrac;
    wp.bassEnergy = smoothBass_;
    wp.beatImpact = smoothBeat_;
    wp.rippleX = dioramaRippleX_;
    wp.rippleZ = dioramaRippleZ_;
    wp.rippleAge = dioramaRippleAge_;
    wp.rippleStrength = dioramaRippleStr_;
    wp.accentR = pal.accent.r;       wp.accentG = pal.accent.g;       wp.accentB = pal.accent.b;
    wp.secR = pal.orbSecondary.r;    wp.secG = pal.orbSecondary.g;    wp.secB = pal.orbSecondary.b;
    wp.bgR = pal.backdrop.r;         wp.bgG = pal.backdrop.g;         wp.bgB = pal.backdrop.b;
    wp.opacity = stageLayerAlpha_;
    wp.isDaylight = pal.isDaylight;
    glFx_.renderDioramaWaterPass(vg, 0.0f, 0.0f, w, h, wp);

    // 2) 3D Perspective Particle Corridor + Inverted Water Reflections (dioramaParticleCorridor.ts)
    const float clusterPulse = resolveDioramaClusterPulse(smoothBeat_, smoothDownbeat_);
    const float cx = w * 0.5f;
    const float focal = std::min(w, h) * 0.85f;
    constexpr int kMotes = 84;
    for (int i = 0; i < kMotes; ++i) {
        const float h1 = hashUnitFloat(seed, 900 + i);
        const float h2 = hashUnitFloat(seed, 1000 + i);
        const float h3 = hashUnitFloat(seed, 1100 + i);
        // Streaming Z depth [0.45 .. 6.5]
        const float zRaw = std::fmod(h1 * 6.0f + timeSec * (0.48f + h2 * 0.25f), 6.0f);
        const float z = 6.45f - zRaw;
        // Two flanking corridor walls + overhead arch
        const float side = (i & 1) ? 1.0f : -1.0f;
        const float wx = side * (0.55f + h2 * 1.45f) * clusterPulse;
        const float wy = (0.14f + h3 * 1.15f) + std::sin(timeSec * 0.9f + static_cast<float>(i)) * 0.08f;

        const float projX = cx + (wx * focal) / z;
        const float projY = horizonY - (wy * focal) / z;
        const float reflY = horizonY + (wy * focal * 0.72f) / z;
        if (projX < -20.0f || projX > w + 20.0f) continue;

        const float depthFade = smoothstep01(6.4f, 4.2f, z) * smoothstep01(0.45f, 1.0f, z);
        const float rad = std::clamp((5.2f / z) * (0.75f + 0.5f * h3) * (1.0f + smoothBeat_ * 0.22f), 1.2f, 6.8f);
        const NVGcolor moteCol = ((i % 4) == 0) ? ui.accent : ui.textPrimary;

        // Above-water luminous floating mote
        nvgBeginPath(vg);
        nvgCircle(vg, projX, projY, rad);
        nvgFillColor(vg, withAlpha(moteCol, 0.72f * depthFade));
        nvgFill(vg);

        // Shimmering reflected mote in the water mirror below
        const float waveDx = std::sin(reflY * 0.14f - timeSec * 4.5f + static_cast<float>(i)) * 3.5f;
        nvgBeginPath(vg);
        nvgEllipse(vg, projX + waveDx, reflY, rad * 1.45f, rad * 0.55f);
        nvgFillColor(vg, withAlpha(moteCol, 0.30f * depthFade));
        nvgFill(vg);
    }

    // 3) Floating 3D Lyric Planes + Water Reflection + Beat Lyric Hop (dioramaBeatRipples.ts)
    std::vector<StageBloomEmitter> bloomEmitters;
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
        const double lineEnd = resolveLineEndSec(doc, q.activeIndex);
        const auto units = buildCjkSemanticUnits(line, 8);
        const float enterE = easeOutCubic(std::clamp(lineEnterTimer_ / 0.34f, 0.0f, 1.0f));
        const float hopPx = resolveDioramaLyricHop(smoothBeat_, smoothDownbeat_) * 38.0f;

        const float fontSize = 44.0f;
        setFontSafe(vg, "sans");
        nvgFontSize(vg, fontSize);
        std::vector<float> uw(units.size(), 0.0f);
        float totalW = 0.0f;
        for (std::size_t i = 0; i < units.size(); ++i) {
            uw[i] = nvgTextBounds(vg, 0.0f, 0.0f, units[i].text.c_str(), nullptr, nullptr);
            totalW += uw[i];
        }
        const float fit = (totalW > w * 0.80f && totalW > 1.0f) ? ((w * 0.80f) / totalW) : 1.0f;
        const float gap = 6.0f * fit;
        const float spanW = totalW * fit + gap * static_cast<float>(std::max<std::size_t>(1, units.size()) - 1);
        const double lineDur = std::max(0.3, lineEnd - line.startSec);

        float cursorX = cx - spanW * 0.5f;
        const float baseAboveY = horizonY - 66.0f;
        const float baseBelowY = horizonY + 54.0f;

        nvgFontSize(vg, fontSize * fit);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        for (std::size_t i = 0; i < units.size(); ++i) {
            const auto& u = units[i];
            const float wPx = uw[i] * fit;
            const float wx = cursorX + wPx * 0.5f;
            const double uStart = (u.endSec > u.startSec)
                ? u.startSec
                : (line.startSec + lineDur * static_cast<double>(i) / static_cast<double>(units.size()));
            const double uEnd = (u.endSec > u.startSec)
                ? u.endSec
                : (line.startSec + lineDur * static_cast<double>(i + 1) / static_cast<double>(units.size()));
            const bool isSinging = (curSec >= uStart && curSec <= uEnd + 0.14);
            const bool isSung = (curSec >= uStart);

            // Singing word hops upward on the beat; reflection mirrors downward!
            const float floatY = std::sin(timeSec * 1.8f + static_cast<float>(i) * 0.7f) * 4.0f;
            const float yHop = isSinging ? hopPx : 0.0f;
            const float wordY = baseAboveY + floatY - yHop + (1.0f - enterE) * 18.0f;
            const float reflY = baseBelowY - floatY * 0.7f + yHop * 0.72f;
            const NVGcolor col = isSinging
                ? mixNvg(ui.textPrimary, ui.accent, 0.42f)
                : (isSung ? ui.textPrimary : withAlpha(ui.textPrimary, 0.48f));

            // (a) Water-mirror inverted reflection below horizon
            nvgSave(vg);
            const float waterSkew = std::sin(timeSec * 3.4f + static_cast<float>(i) * 1.3f) * 0.08f;
            nvgTranslate(vg, wx, reflY);
            nvgSkewX(vg, waterSkew);
            nvgScale(vg, 1.0f, -0.76f);
            nvgFontBlur(vg, 3.2f);
            nvgFillColor(vg, withAlpha(col, (isSinging ? 0.46f : 0.24f) * enterE));
            nvgText(vg, 0.0f, 0.0f, u.text.c_str(), nullptr);
            nvgFontBlur(vg, 0.0f);
            nvgRestore(vg);

            // (b) Crisp floating 3D lyric plane above horizon
            if (isSinging) {
                nvgFontBlur(vg, 6.0f);
                nvgFillColor(vg, withAlpha(ui.accent, 0.58f * enterE));
                nvgText(vg, wx, wordY, u.text.c_str(), nullptr);
                nvgFontBlur(vg, 0.0f);
            }
            nvgFillColor(vg, withAlpha(col, enterE));
            nvgText(vg, wx, wordY, u.text.c_str(), nullptr);

            if (isSinging && bloomEmitters.size() < 4) {
                StageBloomEmitter em{};
                em.x = std::clamp(wx / std::max(1.0f, w), 0.1f, 0.9f);
                em.y = std::clamp(wordY / std::max(1.0f, h), 0.1f, 0.9f);
                em.rx = 0.08f;
                em.ry = 0.06f;
                em.r = ui.accent.r;
                em.g = ui.accent.g;
                em.b = ui.accent.b;
                em.intensity = 0.65f + smoothBeat_ * 0.45f;
                em.softness = 0.65f;
                bloomEmitters.push_back(em);
            }

            cursorX += wPx + gap;
        }

        if (!line.translation.empty()) {
            nvgFontSize(vg, 18.0f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, withAlpha(ui.textSecondary, 0.84f * enterE));
            nvgText(vg, cx, horizonY + 114.0f, truncateUtf8(line.translation, 44).c_str(), nullptr);
        }
    } else if (track) {
        setFontSafe(vg, "sans");
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 40.0f);
        nvgFillColor(vg, withAlpha(ui.textPrimary, 0.94f));
        nvgText(vg, cx, horizonY - 56.0f, truncateUtf8(track->title, 28).c_str(), nullptr);

        // Mirrored title reflection in water
        nvgSave(vg);
        nvgTranslate(vg, cx, horizonY + 46.0f);
        nvgScale(vg, 1.0f, -0.74f);
        nvgFontBlur(vg, 3.0f);
        nvgFillColor(vg, withAlpha(ui.textPrimary, 0.34f));
        nvgText(vg, 0.0f, 0.0f, truncateUtf8(track->title, 28).c_str(), nullptr);
        nvgFontBlur(vg, 0.0f);
        nvgRestore(vg);
    }

    // Horizon specular bloom emitter
    {
        StageBloomEmitter horEm{};
        horEm.x = 0.5f;
        horEm.y = horizonFrac;
        horEm.rx = 0.46f;
        horEm.ry = 0.035f;
        horEm.r = pal.accent.r;
        horEm.g = pal.accent.g;
        horEm.b = pal.accent.b;
        horEm.intensity = 0.44f + smoothBass_ * 0.25f;
        horEm.softness = 0.75f;
        bloomEmitters.push_back(horEm);
        glFx_.renderBloomPass(
            vg, 0.0f, 0.0f, w, h,
            bloomEmitters.data(), static_cast<int>(bloomEmitters.size()),
            (pal.isDaylight ? 0.22f : 0.44f) * stageLayerAlpha_, 0.0022f, pal.isDaylight);
    }

    nvgRestore(vg);
}

// ============================================================================
// 17. Nebbia (雾笺) — Fogged Rainy Bus Window / Dream-Sea Aquarium + Wiped-Fog Lyrics
// ============================================================================

void LyricStageRenderer::drawNebbia(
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
    (void)curSec;
    nvgSave(vg);

    const auto ui = makeUiTokens(pal);
    const std::uint32_t seed = songProgram_.songSeed;
    const bool aquariumMode = ((seed & 3u) == 3u); // ~25% songs evoke dream-sea jellyfish aquarium

    float wipeProg = 0.5f;
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const auto& ln = doc.lines[static_cast<std::size_t>(q.activeIndex)];
        const double lineEnd = resolveLineEndSec(doc, q.activeIndex);
        wipeProg = static_cast<float>(std::clamp(
            (curSec - ln.startSec) / std::max(0.25, lineEnd - ln.startSec), 0.0, 1.0));
    } else {
        wipeProg = 0.5f + 0.35f * std::sin(timeSec * 0.45f);
    }

    // Smooth warm breath condensation bloom during line transition (nebbiaBreath.ts)
    float breathFog = 0.0f;
    if (nebbiaBreathAge_ >= 0.0f && nebbiaBreathAge_ < 1.35f) {
        const float u = nebbiaBreathAge_ / 1.35f;
        breathFog = std::sin(u * kPi) * 0.68f;
    }

    // 1) Dedicated GPU Fogged Glass + Raindrop Refraction + Dual Cursor Spotlights Pass
    NebbiaGlassParams np{};
    np.timeSec = timeSec;
    np.spotX = nebbiaCursorX_;
    np.spotY = nebbiaCursorY_;
    np.wipeProgress = wipeProg;
    np.breathFog = breathFog;
    np.rainStrength = 0.78f;
    np.beatImpact = smoothBeat_;
    np.vocalEnergy = smoothMid_;
    np.aquariumMode = aquariumMode ? 1.0f : 0.0f;
    np.accentR = pal.accent.r;       np.accentG = pal.accent.g;       np.accentB = pal.accent.b;
    np.secR = pal.orbSecondary.r;    np.secG = pal.orbSecondary.g;    np.secB = pal.orbSecondary.b;
    np.bgR = pal.backdrop.r;         np.bgG = pal.backdrop.g;         np.bgB = pal.backdrop.b;
    np.opacity = stageLayerAlpha_;
    np.isDaylight = pal.isDaylight;
    glFx_.renderNebbiaGlassPass(vg, 0.0f, 0.0f, w, h, np);

    // 2) Wiped-Fog Handwritten Lyric Reveal + Clinging Water-Bead Highlights (nebbiaConstants.ts endBead)
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
        const float fontSize = 46.0f;
        setFontSafe(vg, "serif");
        nvgFontSize(vg, fontSize);
        const std::string displayTxt = truncateUtf8(line.text, 28);
        const float fullW = nvgTextBounds(vg, 0.0f, 0.0f, displayTxt.c_str(), nullptr, nullptr);
        const float startX = w * 0.5f - fullW * 0.5f;
        const float cy = h * 0.48f;
        const float wipeX = startX + fullW * wipeProg;

        // Soft ghost outline of unsung text faintly visible through mist
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFontBlur(vg, 4.0f);
        nvgFillColor(vg, withAlpha(ui.textPrimary, pal.isDaylight ? 0.16f : 0.14f));
        nvgText(vg, startX, cy, displayTxt.c_str(), nullptr);
        nvgFontBlur(vg, 0.0f);

        // Clear wiped-fog luminous strokes clipped smoothly up to the active cursor tip
        nvgSave(vg);
        nvgIntersectScissor(vg, startX - 24.0f, cy - fontSize * 1.1f, fullW * wipeProg + 32.0f, fontSize * 2.2f);
        // Dark wet-glass rim around wiped letters
        nvgFontBlur(vg, 5.0f);
        nvgFillColor(vg, nvgRGBA(8, 14, 24, pal.isDaylight ? 55 : 160));
        nvgText(vg, startX, cy + 2.0f, displayTxt.c_str(), nullptr);
        nvgFontBlur(vg, 0.0f);

        // Luminous warm/aqua glass-traced glyph ink
        const NVGcolor inkCol = pal.isDaylight
            ? nvgRGB(24, 34, 52)
            : mixNvg(nvgRGB(255, 252, 244), ui.accent, aquariumMode ? 0.32f : 0.14f);
        nvgFillColor(vg, withAlpha(inkCol, 0.96f));
        nvgText(vg, startX, cy, displayTxt.c_str(), nullptr);
        nvgRestore(vg);

        // Clinging water beads & occasional slow drip under wiped lyric strokes
        const auto cps = splitUtf8Codepoints(displayTxt);
        const int beadCount = std::min<int>(8, static_cast<int>(cps.size()));
        for (int b = 0; b < beadCount; ++b) {
            const float frac = (static_cast<float>(b) + 0.5f) / static_cast<float>(std::max(1, beadCount));
            if (frac > wipeProg) break;
            const float bx = startX + fullW * frac;
            const float dripDrop = ((b % 3) == 1)
                ? std::fmod(std::max(0.0f, lineEnterTimer_ - frac * 1.2f) * (18.0f + smoothKick_ * 14.0f), 64.0f)
                : 0.0f;
            const float by = cy + fontSize * 0.42f + dripDrop;
            const float br = (b % 3 == 1) ? 3.2f : 2.3f;

            // Translucent water bead + bright top specular pinpoint
            nvgBeginPath(vg);
            nvgEllipse(vg, bx, by, br, br * 1.28f);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, pal.isDaylight ? 115 : 145));
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgCircle(vg, bx - br * 0.3f, by - br * 0.35f, br * 0.38f);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, 235));
            nvgFill(vg);
        }

        // Glowing warm writing-tip halo right at wipeX
        NVGpaint tipGlow = nvgRadialGradient(
            vg, wipeX, cy, 2.0f, 36.0f,
            withAlpha(aquariumMode ? ui.accent : nvgRGB(255, 236, 200), 0.42f),
            nvgRGBA(255, 255, 255, 0));
        nvgBeginPath(vg);
        nvgCircle(vg, wipeX, cy, 36.0f);
        nvgFillPaint(vg, tipGlow);
        nvgFill(vg);

        if (!line.translation.empty()) {
            setFontSafe(vg, "sans");
            nvgFontSize(vg, 18.0f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, withAlpha(ui.textSecondary, 0.86f));
            nvgText(vg, w * 0.5f, cy + 56.0f, truncateUtf8(line.translation, 42).c_str(), nullptr);
        }
    } else if (track) {
        setFontSafe(vg, "serif");
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 40.0f);
        nvgFillColor(vg, withAlpha(ui.textPrimary, 0.90f));
        nvgText(vg, w * 0.5f, h * 0.47f, truncateUtf8(track->title, 28).c_str(), nullptr);
        setFontSafe(vg, "sans");
        nvgFontSize(vg, 17.0f);
        nvgFillColor(vg, withAlpha(ui.textSecondary, 0.78f));
        nvgText(vg, w * 0.5f, h * 0.47f + 40.0f, truncateUtf8(track->artist, 32).c_str(), nullptr);
    }

    // Subtle breath condensation puff during line yields
    if (breathFog > 0.02f) {
        NVGpaint puff = nvgRadialGradient(
            vg, w * 0.5f, h * 0.48f, 40.0f, w * 0.42f,
            nvgRGBA(235, 242, 252, static_cast<int>(breathFog * 76.0f)),
            nvgRGBA(235, 242, 252, 0));
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, 0.0f, w, h);
        nvgFillPaint(vg, puff);
        nvgFill(vg);
    }

    nvgRestore(vg);
}

// ============================================================================
// 18. Machi (町景) — Switch-Native Procedural Miniature Nocturnal Street + Wet Road Reflection
// ============================================================================

void LyricStageRenderer::drawMachi(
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
    (void)curSec;
    nvgSave(vg);

    const auto ui = makeUiTokens(pal);
    const std::uint32_t seed = songProgram_.songSeed;
    // 3 upstream-inspired nocturnal miniature scenes: 0=Konbini Corner, 1=Highway Gas Station, 2=Cyber Neon Alley
    const int sceneKind = static_cast<int>(seed % 3u);
    const bool isSnow = ((seed >> 3) & 3u) == 0u;
    const float roadY = h * 0.67f;
    const float panX = std::sin(machiScroll_ * 0.22f) * 28.0f;

    // 1) Twilight / Deep Nocturnal Sky Gradient + Distant City Skyline
    {
        NVGpaint sky = nvgLinearGradient(
            vg, 0.0f, 0.0f, 0.0f, roadY,
            pal.isDaylight ? nvgRGB(130, 165, 215) : nvgRGB(10, 14, 28),
            pal.isDaylight ? nvgRGB(238, 210, 198) : mixNvg(nvgRGB(22, 26, 48), toNvg(pal.orbPrimary, 1.0f), 0.35f));
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, 0.0f, w, roadY);
        nvgFillPaint(vg, sky);
        nvgFill(vg);

        // Distant parallax apartment/tower skyline silhouettes with lit micro-windows
        for (int b = 0; b < 14; ++b) {
            const float bw = 72.0f + hashUnitFloat(seed, 1200 + b) * 68.0f;
            const float bh = 110.0f + hashUnitFloat(seed, 1220 + b) * 190.0f;
            const float bx = static_cast<float>(b) * 96.0f - 40.0f + panX * 0.35f;
            const float by = roadY - bh;
            nvgBeginPath(vg);
            nvgRect(vg, bx, by, bw, bh);
            nvgFillColor(vg, pal.isDaylight ? nvgRGBA(92, 112, 148, 120) : nvgRGBA(14, 18, 34, 215));
            nvgFill(vg);

            // Warm lit distant apartment windows
            for (int wy = 0; wy < 5; ++wy) {
                for (int wx = 0; wx < 3; ++wx) {
                    if (hashUnitFloat(seed, 1300 + b * 23 + wy * 5 + wx) > 0.62f) {
                        nvgBeginPath(vg);
                        nvgRect(vg, bx + 12.0f + static_cast<float>(wx) * 18.0f, by + 18.0f + static_cast<float>(wy) * 24.0f, 9.0f, 12.0f);
                        nvgFillColor(vg, nvgRGBA(255, 214, 145, pal.isDaylight ? 90 : 145));
                        nvgFill(vg);
                    }
                }
            }
        }
    }

    // Helper lambda draws the hero miniature architecture (reused inverted for wet-asphalt reflection!)
    std::vector<StageBloomEmitter> bloomEmitters;
    auto drawHeroStreet = [&](bool isReflection, float alphaMul) {
        nvgSave(vg);
        nvgTranslate(vg, panX, 0.0f);
        const float lampGlow = 0.82f + machiLampPulse_ * 0.28f;

        if (sceneKind == 0) {
            // Scene 0: Japanese Midnight Convenience Store (Konbini Corner) + Vending Machine
            const float sx = w * 0.22f;
            const float sw = w * 0.50f;
            const float sh = 178.0f;
            const float sy = roadY - sh;

            // Main store building shell
            nvgBeginPath(vg);
            nvgRect(vg, sx, sy, sw, sh);
            nvgFillColor(vg, nvgRGBA(26, 30, 44, static_cast<int>(242.0f * alphaMul)));
            nvgFill(vg);

            // Iconic Konbini tri-color backlit awning fascia (Teal / Pure White / Warm Orange)
            nvgBeginPath(vg);
            nvgRect(vg, sx - 10.0f, sy + 14.0f, sw + 20.0f, 11.0f);
            nvgFillColor(vg, nvgRGBA(46, 196, 182, static_cast<int>(245.0f * alphaMul * lampGlow)));
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgRect(vg, sx - 10.0f, sy + 25.0f, sw + 20.0f, 14.0f);
            nvgFillColor(vg, nvgRGBA(250, 252, 255, static_cast<int>(248.0f * alphaMul)));
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgRect(vg, sx - 10.0f, sy + 39.0f, sw + 20.0f, 9.0f);
            nvgFillColor(vg, nvgRGBA(255, 145, 77, static_cast<int>(245.0f * alphaMul * lampGlow)));
            nvgFill(vg);

            // Warm illuminated glass storefront interior + shelf silhouettes
            const float winY = sy + 58.0f;
            const float winH = sh - 66.0f;
            NVGpaint interior = nvgLinearGradient(
                vg, sx, winY, sx, roadY,
                nvgRGBA(255, 244, 218, static_cast<int>(232.0f * alphaMul)),
                nvgRGBA(255, 215, 155, static_cast<int>(195.0f * alphaMul)));
            nvgBeginPath(vg);
            nvgRoundedRect(vg, sx + 18.0f, winY, sw - 36.0f, winH, 4.0f);
            nvgFillPaint(vg, interior);
            nvgFill(vg);

            // Glass mullions + warm store shelf lines
            nvgBeginPath(vg);
            for (int m = 1; m <= 4; ++m) {
                const float mx = sx + 18.0f + (sw - 36.0f) * (static_cast<float>(m) / 5.0f);
                nvgMoveTo(vg, mx, winY);
                nvgLineTo(vg, mx, roadY - 8.0f);
            }
            nvgStrokeColor(vg, nvgRGBA(28, 34, 48, static_cast<int>(190.0f * alphaMul)));
            nvgStrokeWidth(vg, 3.0f);
            nvgStroke(vg);

            // Glowing roadside vending machine on right flank
            const float vx = sx + sw + 26.0f;
            const float vw = 58.0f;
            const float vh = 104.0f;
            nvgBeginPath(vg);
            nvgRoundedRect(vg, vx, roadY - vh, vw, vh, 4.0f);
            nvgFillColor(vg, nvgRGBA(225, 232, 245, static_cast<int>(220.0f * alphaMul)));
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgRoundedRect(vg, vx + 7.0f, roadY - vh + 10.0f, vw - 14.0f, 44.0f, 3.0f);
            nvgFillColor(vg, withAlpha(ui.accent, 0.92f * alphaMul));
            nvgFill(vg);
        } else if (sceneKind == 1) {
            // Scene 1: Nocturnal Highway Gas Station Canopy
            const float cxS = w * 0.16f;
            const float cwS = w * 0.68f;
            const float canopyY = roadY - 196.0f;

            // Cantilevered illuminated roof canopy
            nvgBeginPath(vg);
            nvgRoundedRect(vg, cxS, canopyY, cwS, 30.0f, 4.0f);
            nvgFillColor(vg, nvgRGBA(242, 246, 255, static_cast<int>(236.0f * alphaMul)));
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgRect(vg, cxS, canopyY + 24.0f, cwS, 8.0f);
            nvgFillColor(vg, withAlpha(ui.accent, 0.96f * alphaMul * lampGlow));
            nvgFill(vg);

            // Canopy support pillars + glowing fuel islands
            for (int pIdx = 0; pIdx < 3; ++pIdx) {
                const float px = cxS + cwS * (0.18f + static_cast<float>(pIdx) * 0.32f);
                nvgBeginPath(vg);
                nvgRect(vg, px - 9.0f, canopyY + 32.0f, 18.0f, roadY - (canopyY + 32.0f));
                nvgFillColor(vg, nvgRGBA(36, 42, 58, static_cast<int>(240.0f * alphaMul)));
                nvgFill(vg);

                // Downward canopy floodlight pool
                if (!isReflection) {
                    NVGpaint cone = nvgRadialGradient(
                        vg, px, canopyY + 36.0f, 8.0f, 170.0f,
                        nvgRGBA(255, 244, 210, static_cast<int>(64.0f * lampGlow)),
                        nvgRGBA(255, 244, 210, 0));
                    nvgBeginPath(vg);
                    nvgCircle(vg, px, canopyY + 110.0f, 170.0f);
                    nvgFillPaint(vg, cone);
                    nvgFill(vg);
                }

                // Luminous pump display
                nvgBeginPath(vg);
                nvgRoundedRect(vg, px - 24.0f, roadY - 62.0f, 48.0f, 54.0f, 5.0f);
                nvgFillColor(vg, nvgRGBA(218, 224, 236, static_cast<int>(230.0f * alphaMul)));
                nvgFill(vg);
                nvgBeginPath(vg);
                nvgRect(vg, px - 15.0f, roadY - 52.0f, 30.0f, 18.0f);
                nvgFillColor(vg, nvgRGBA(255, 184, 77, static_cast<int>(235.0f * alphaMul)));
                nvgFill(vg);
            }
        } else {
            // Scene 2: Cyber Neon Night Alley (Kowloon / Shinjuku vertical neon signs)
            for (int b = 0; b < 5; ++b) {
                const float bx = w * (0.08f + static_cast<float>(b) * 0.175f);
                const float bw = w * 0.155f;
                const float bh = 165.0f + hashUnitFloat(seed, 1400 + b) * 95.0f;
                const float by = roadY - bh;

                nvgBeginPath(vg);
                nvgRect(vg, bx, by, bw, bh);
                nvgFillColor(vg, nvgRGBA(20, 22, 36, static_cast<int>(242.0f * alphaMul)));
                nvgFill(vg);

                // Vertical glowing neon blade sign
                const NVGcolor neon = (b % 3 == 0)
                    ? nvgRGBA(255, 72, 146, static_cast<int>(240.0f * alphaMul * lampGlow))
                    : ((b % 3 == 1)
                        ? nvgRGBA(58, 224, 245, static_cast<int>(240.0f * alphaMul * lampGlow))
                        : nvgRGBA(255, 198, 72, static_cast<int>(240.0f * alphaMul * lampGlow)));
                nvgBeginPath(vg);
                nvgRoundedRect(vg, bx + bw - 14.0f, by + 22.0f, 24.0f, 82.0f, 5.0f);
                nvgFillColor(vg, nvgRGBA(16, 18, 30, static_cast<int>(230.0f * alphaMul)));
                nvgFill(vg);
                nvgStrokeColor(vg, neon);
                nvgStrokeWidth(vg, 2.6f);
                nvgStroke(vg);

                // Warm ground-floor ramen/bar window
                nvgBeginPath(vg);
                nvgRoundedRect(vg, bx + 16.0f, roadY - 68.0f, bw - 32.0f, 56.0f, 4.0f);
                nvgFillColor(vg, nvgRGBA(255, 206, 128, static_cast<int>(195.0f * alphaMul)));
                nvgFill(vg);
            }
        }

        // Tall utility pole + hanging catenary wires + glowing streetlamp
        const float poleX = w * 0.11f;
        nvgBeginPath(vg);
        nvgRect(vg, poleX - 3.5f, roadY - 260.0f, 7.0f, 260.0f);
        nvgFillColor(vg, nvgRGBA(24, 28, 42, static_cast<int>(240.0f * alphaMul)));
        nvgFill(vg);
        nvgBeginPath(vg);
        nvgMoveTo(vg, poleX, roadY - 245.0f);
        nvgQuadTo(vg, w * 0.5f, roadY - 190.0f, w * 0.92f, roadY - 242.0f);
        nvgStrokeColor(vg, nvgRGBA(20, 24, 38, static_cast<int>(150.0f * alphaMul)));
        nvgStrokeWidth(vg, 1.4f);
        nvgStroke(vg);

        // Glowing warm streetlamp bulb
        const float lampX = poleX + 34.0f;
        const float lampY = roadY - 244.0f;
        nvgBeginPath(vg);
        nvgMoveTo(vg, poleX, roadY - 246.0f);
        nvgLineTo(vg, lampX, lampY);
        nvgStrokeColor(vg, nvgRGBA(32, 36, 52, static_cast<int>(240.0f * alphaMul)));
        nvgStrokeWidth(vg, 3.0f);
        nvgStroke(vg);

        nvgBeginPath(vg);
        nvgCircle(vg, lampX, lampY + 4.0f, 6.5f);
        nvgFillColor(vg, nvgRGBA(255, 236, 178, static_cast<int>(248.0f * alphaMul * lampGlow)));
        nvgFill(vg);

        if (!isReflection) {
            StageBloomEmitter lampEm{};
            lampEm.x = std::clamp((lampX + panX) / std::max(1.0f, w), 0.04f, 0.96f);
            lampEm.y = std::clamp(lampY / std::max(1.0f, h), 0.04f, 0.96f);
            lampEm.rx = 0.07f;
            lampEm.ry = 0.11f;
            lampEm.r = 1.0f;
            lampEm.g = 0.88f;
            lampEm.b = 0.62f;
            lampEm.intensity = 0.72f * lampGlow;
            lampEm.softness = 0.68f;
            bloomEmitters.push_back(lampEm);
        }

        nvgRestore(vg);
    };

    // Draw upright hero street architecture
    drawHeroStreet(false, 1.0f);

    // 2) Rain-Slicked Wet Asphalt Road + Inverted Mirrored Reflections
    {
        NVGpaint road = nvgLinearGradient(
            vg, 0.0f, roadY, 0.0f, h,
            nvgRGBA(14, 17, 28, 248),
            nvgRGBA(8, 10, 18, 255));
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, roadY, w, h - roadY);
        nvgFillPaint(vg, road);
        nvgFill(vg);

        // Inverted mirrored reflection clipped to wet asphalt below roadY
        nvgSave(vg);
        nvgIntersectScissor(vg, 0.0f, roadY, w, h - roadY);
        nvgTranslate(vg, 0.0f, roadY * 2.0f);
        nvgScale(vg, 1.0f, -0.78f);
        drawHeroStreet(true, 0.34f);
        nvgRestore(vg);

        // Horizontal wet-road specular shimmer lines & zebra crosswalk markings
        for (int s = 0; s < 14; ++s) {
            const float sy = roadY + 12.0f + static_cast<float>(s) * 14.0f;
            const float sw = 90.0f + hashUnitFloat(seed, 1500 + s) * 260.0f;
            const float sx = hashUnitFloat(seed, 1520 + s) * (w - sw) + std::sin(timeSec * 2.0f + static_cast<float>(s)) * 8.0f;
            nvgBeginPath(vg);
            nvgRect(vg, sx, sy, sw, 1.8f);
            nvgFillColor(vg, withAlpha(ui.accent, 0.10f + smoothBeat_ * 0.08f));
            nvgFill(vg);
        }

        // Subtle crisp road curb line
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, roadY - 2.0f, w, 3.0f);
        nvgFillColor(vg, nvgRGBA(220, 230, 248, 65));
        nvgFill(vg);
    }

    // 3) Atmospheric Rain Streaks + Puddle Splash Rings (or Falling Winter Snow)
    if (isSnow) {
        for (int i = 0; i < 64; ++i) {
            const float sx = std::fmod(hashUnitFloat(seed, 1600 + i) * w + timeSec * (14.0f + (i % 5) * 4.0f) + std::sin(timeSec + static_cast<float>(i)) * 18.0f, w + 40.0f) - 20.0f;
            const float sy = std::fmod(hashUnitFloat(seed, 1680 + i) * h + timeSec * (34.0f + (i % 4) * 12.0f), h + 20.0f) - 10.0f;
            const float sr = 1.6f + hashUnitFloat(seed, 1760 + i) * 2.6f;
            nvgBeginPath(vg);
            nvgCircle(vg, sx, sy, sr);
            nvgFillColor(vg, nvgRGBA(245, 250, 255, 165));
            nvgFill(vg);
        }
    } else {
        nvgBeginPath(vg);
        for (int i = 0; i < 68; ++i) {
            const float rx = std::fmod(hashUnitFloat(seed, 1600 + i) * (w + 140.0f) - timeSec * 120.0f + w * 4.0f, w + 140.0f) - 70.0f;
            const float ry = std::fmod(hashUnitFloat(seed, 1680 + i) * h + timeSec * (440.0f + (i % 4) * 85.0f), h + 40.0f) - 20.0f;
            nvgMoveTo(vg, rx, ry);
            nvgLineTo(vg, rx - 5.0f, ry + 22.0f);
        }
        nvgStrokeColor(vg, nvgRGBA(210, 228, 252, 82));
        nvgStrokeWidth(vg, 1.1f);
        nvgStroke(vg);

        // Tiny elliptical puddle ripple splashes on wet road
        for (int p = 0; p < 8; ++p) {
            const float phase = std::fmod(timeSec * 1.4f + hashUnitFloat(seed, 1800 + p) * 3.0f, 1.0f);
            const float px = w * (0.08f + hashUnitFloat(seed, 1820 + p) * 0.84f);
            const float py = roadY + 14.0f + hashUnitFloat(seed, 1840 + p) * (h - roadY - 40.0f);
            nvgBeginPath(vg);
            nvgEllipse(vg, px, py, 4.0f + phase * 18.0f, 1.5f + phase * 5.0f);
            nvgStrokeColor(vg, nvgRGBA(225, 238, 255, static_cast<int>((1.0f - phase) * 95.0f)));
            nvgStrokeWidth(vg, 1.1f);
            nvgStroke(vg);
        }
    }

    // 4) Diegetic Floating Sky-Billboard Lyrics above the Miniature Street Roofline
    if (q.activeIndex >= 0 && q.activeIndex < static_cast<int>(doc.lines.size())) {
        const auto& line = doc.lines[static_cast<std::size_t>(q.activeIndex)];
        const float enterE = easeOutCubic(std::clamp(lineEnterTimer_ / 0.34f, 0.0f, 1.0f));
        const float ly = h * 0.25f + (1.0f - enterE) * 14.0f;

        setFontSafe(vg, "sans");
        nvgFontSize(vg, 40.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        const auto wrapped = wrapTextLines(vg, line.text, w * 0.78f, 2);
        const float lh = 48.0f;
        const float sy0 = ly - (static_cast<float>(wrapped.size() - 1) * lh) * 0.5f;

        for (std::size_t r = 0; r < wrapped.size(); ++r) {
            const float yRow = sy0 + static_cast<float>(r) * lh;
            nvgFontBlur(vg, 8.0f);
            nvgFillColor(vg, withAlpha(ui.accent, (0.48f + machiLampPulse_ * 0.24f) * enterE));
            nvgText(vg, w * 0.5f, yRow, wrapped[r].c_str(), nullptr);
            nvgFontBlur(vg, 0.0f);
            nvgFillColor(vg, nvgRGBA(252, 254, 255, static_cast<int>(246.0f * enterE)));
            nvgText(vg, w * 0.5f, yRow, wrapped[r].c_str(), nullptr);
        }

        if (!line.translation.empty()) {
            nvgFontSize(vg, 17.5f);
            nvgFillColor(vg, nvgRGBA(218, 228, 245, static_cast<int>(218.0f * enterE)));
            nvgText(vg, w * 0.5f, sy0 + static_cast<float>(wrapped.size()) * lh + 10.0f,
                    truncateUtf8(line.translation, 44).c_str(), nullptr);
        }

        StageBloomEmitter signEm{};
        signEm.x = 0.5f;
        signEm.y = 0.25f;
        signEm.rx = 0.28f;
        signEm.ry = 0.06f;
        signEm.r = ui.accent.r;
        signEm.g = ui.accent.g;
        signEm.b = ui.accent.b;
        signEm.intensity = 0.45f + machiLampPulse_ * 0.30f;
        signEm.softness = 0.70f;
        bloomEmitters.push_back(signEm);
    } else if (track) {
        setFontSafe(vg, "sans");
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 38.0f);
        nvgFillColor(vg, nvgRGBA(250, 252, 255, 238));
        nvgText(vg, w * 0.5f, h * 0.24f, truncateUtf8(track->title, 28).c_str(), nullptr);
        nvgFontSize(vg, 16.5f);
        nvgFillColor(vg, withAlpha(ui.accent, 0.90f));
        nvgText(vg, w * 0.5f, h * 0.24f + 38.0f, truncateUtf8(track->artist, 32).c_str(), nullptr);
    }

    if (!bloomEmitters.empty()) {
        glFx_.renderBloomPass(
            vg, 0.0f, 0.0f, w, h,
            bloomEmitters.data(), static_cast<int>(bloomEmitters.size()),
            (pal.isDaylight ? 0.20f : 0.42f) * stageLayerAlpha_, 0.0022f, pal.isDaylight);
    }

    nvgRestore(vg);
}

} // namespace folia::app
