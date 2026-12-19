#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include "folia/bg_ipc.hpp"
#include "folia/types.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {

using tsl::gfx::Color;
using tsl::gfx::Renderer;

struct RgbF {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

RgbF sourceDefaultAccent(std::uint8_t srcId) {
    switch (static_cast<folia::SourceId>(srcId)) {
        case folia::SourceId::Netease:   return {0.92f, 0.24f, 0.28f}; // NetEase Crimson
        case folia::SourceId::QQ:        return {0.18f, 0.80f, 0.44f}; // QQ Emerald
        case folia::SourceId::Navidrome: return {0.26f, 0.54f, 0.96f}; // Navidrome Blue
        case folia::SourceId::Local:
        default:                         return {0.46f, 0.44f, 0.92f}; // Local Indigo
    }
}

RgbF brightenRgb(const RgbF& c, float lift) {
    return {
        std::clamp(c.r + (1.0f - c.r) * lift, 0.0f, 1.0f),
        std::clamp(c.g + (1.0f - c.g) * lift, 0.0f, 1.0f),
        std::clamp(c.b + (1.0f - c.b) * lift, 0.0f, 1.0f),
    };
}

RgbF darkenRgb(const RgbF& c, float factor) {
    return {
        std::clamp(c.r * factor, 0.0f, 1.0f),
        std::clamp(c.g * factor, 0.0f, 1.0f),
        std::clamp(c.b * factor, 0.0f, 1.0f),
    };
}

RgbF mixRgb(const RgbF& a, const RgbF& b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return {
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
    };
}

float rgbLum(const RgbF& c) {
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

Color rgbToTsl(const RgbF& c, u8 alpha4 = 0xF) {
    auto q = [](float v) -> u8 {
        return static_cast<u8>(std::clamp(static_cast<int>(std::lround(v * 15.0f)), 0, 15));
    };
    return Color{q(c.r), q(c.g), q(c.b), alpha4};
}

// ============================================================================
// Sub-Pixel SDF Anti-Aliased Vector Primitives (smooth under Switch 1.5x scale)
// ============================================================================

inline float smoothCoverage(float sdf, float aaHalf = 0.72f) {
    const float t = std::clamp((aaHalf - sdf) / (2.0f * aaHalf), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline void blendPixelAA(Renderer* r, s32 x, s32 y, const RgbF& col, float alpha01) {
    if (alpha01 <= 0.02f) return;
    const u8 a4 = static_cast<u8>(std::clamp(static_cast<int>(std::lround(alpha01 * 15.0f)), 0, 15));
    if (a4 == 0) return;
    r->setPixelBlendSrc(x, y, rgbToTsl(col, a4));
}

inline float sdCircle(float px, float py, float cx, float cy, float rad) {
    const float dx = px - cx;
    const float dy = py - cy;
    return std::sqrt(dx * dx + dy * dy) - rad;
}

inline float sdRoundedBox(float px, float py, float cx, float cy, float hw, float hh, float rad) {
    const float r = std::min(rad, std::min(hw, hh));
    const float qx = std::fabs(px - cx) - (hw - r);
    const float qy = std::fabs(py - cy) - (hh - r);
    const float out = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) +
                                std::max(qy, 0.0f) * std::max(qy, 0.0f));
    const float in = std::min(std::max(qx, qy), 0.0f);
    return out + in - r;
}

inline float sdSegment(float px, float py, float ax, float ay, float bx, float by) {
    const float pax = px - ax, pay = py - ay;
    const float bax = bx - ax, bay = by - ay;
    const float denom = bax * bax + bay * bay;
    const float h = (denom > 1e-6f) ? std::clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
    const float dx = pax - bax * h;
    const float dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

inline float sdRoundedTriangle(
    float px, float py,
    float ax, float ay, float bx, float by, float cx, float cy,
    float cornerRad) {
    const float d0 = sdSegment(px, py, ax, ay, bx, by);
    const float d1 = sdSegment(px, py, bx, by, cx, cy);
    const float d2 = sdSegment(px, py, cx, cy, ax, ay);
    const float d = std::min({d0, d1, d2});
    const float s0 = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    const float s1 = (cx - bx) * (py - by) - (cy - by) * (px - bx);
    const float s2 = (ax - cx) * (py - cy) - (ay - cy) * (px - cx);
    const bool inside = (s0 >= 0.0f && s1 >= 0.0f && s2 >= 0.0f) ||
                        (s0 <= 0.0f && s1 <= 0.0f && s2 <= 0.0f);
    return (inside ? -d : d) - cornerRad;
}

// Exact Euclidean SDF for a circular arc centered at (cx, cy) oriented rightward (+X)
// spanning [-halfAng, +halfAng] with exact semicircular rounded end-caps (Inigo Quilez sdArc).
inline float sdArcRoundCap(
    float px, float py,
    float cx, float cy,
    float rad,
    float halfAng,
    float halfThick) {
    const float dx = px - cx;
    const float dy = std::fabs(py - cy);
    const float scx = std::cos(halfAng);
    const float scy = std::sin(halfAng);
    // If angle is past the arc aperture, measure exact Euclidean distance to the arc endpoint cap
    const float dist = (scy * dx < scx * dy)
        ? std::hypot(dx - scx * rad, dy - scy * rad)
        : std::fabs(std::hypot(dx, dy) - rad);
    return dist - halfThick;
}

// Exact Euclidean SDF for a convex polygon (CCW or CW) rounded outward by cornerRad
template <std::size_t N>
inline float sdRoundedConvexPoly(
    float px, float py,
    const float (&vx)[N],
    const float (&vy)[N],
    float cornerRad) {
    float minD = 1e9f;
    bool allPos = true;
    bool allNeg = true;
    for (std::size_t i = 0; i < N; ++i) {
        const std::size_t j = (i + 1) % N;
        minD = std::min(minD, sdSegment(px, py, vx[i], vy[i], vx[j], vy[j]));
        const float cross = (vx[j] - vx[i]) * (py - vy[i]) - (vy[j] - vy[i]) * (px - vx[i]);
        if (cross < 0.0f) allPos = false;
        if (cross > 0.0f) allNeg = false;
    }
    const bool inside = allPos || allNeg;
    return (inside ? -minD : minD) - cornerRad;
}

// 2x2 Rotated-Grid Supersampling (RGSS) rasterizer for razor-sharp SDF vector icons on RGBA4444
template <typename SdfFn>
void drawSdfIconSS2x2(Renderer* r, s32 x0, s32 y0, s32 x1, s32 y1, const RgbF& col, SdfFn&& evalSdf) {
    static constexpr float kOx[4] = {0.375f, 0.875f, 0.125f, 0.625f};
    static constexpr float kOy[4] = {0.125f, 0.375f, 0.625f, 0.875f};
    for (s32 py = y0; py <= y1; ++py) {
        for (s32 px = x0; px <= x1; ++px) {
            float covSum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                const float d = evalSdf(static_cast<float>(px) + kOx[k], static_cast<float>(py) + kOy[k]);
                covSum += smoothCoverage(d, 0.44f);
            }
            const float cov = covSum * 0.25f;
            if (cov > 0.015f) {
                blendPixelAA(r, px, py, col, cov);
            }
        }
    }
}

// Fast anti-aliased rounded rectangle card with optional seamless rounded border.
// Uses bulk drawRect for the strict opaque interior and SDF AA strictly on the outer ring/corners.
void drawRoundedCardAA(
    Renderer* r,
    s32 x, s32 y, s32 w, s32 h,
    float rad,
    const RgbF& fillCol,
    float fillAlpha,
    float borderThick,
    const RgbF& borderCol,
    float borderAlpha = 1.0f) {
    if (w <= 0 || h <= 0) return;
    const float cx = static_cast<float>(x) + static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(y) + static_cast<float>(h) * 0.5f;
    const float hw = static_cast<float>(w) * 0.5f;
    const float hh = static_cast<float>(h) * 0.5f;
    rad = std::min(rad, std::min(hw, hh));

    // Safe inner axis-aligned region that is 100% pure fill (zero border, zero rounded corner)
    const s32 inset = static_cast<s32>(std::ceil(std::max(rad, borderThick) + 2.0f));
    const bool hasFastCore = (w > inset * 2 && h > inset * 2);
    const s32 coreX0 = x + inset;
    const s32 coreY0 = y + inset;
    const s32 coreX1 = x + w - inset;
    const s32 coreY1 = y + h - inset;

    if (hasFastCore && fillAlpha > 0.02f) {
        const Color fc = rgbToTsl(fillCol, static_cast<u8>(std::clamp(static_cast<int>(std::lround(fillAlpha * 15.0f)), 0, 15)));
        for (s32 py = coreY0; py < coreY1; ++py) {
            for (s32 px = coreX0; px < coreX1; ++px) {
                r->setPixelBlendSrc(px, py, fc);
            }
        }
    }

    const s32 pad = 2;
    for (s32 py = y - pad; py < y + h + pad; ++py) {
        for (s32 px = x - pad; px < x + w + pad; ++px) {
            if (hasFastCore && px >= coreX0 && px < coreX1 && py >= coreY0 && py < coreY1) {
                px = coreX1 - 1;
                continue;
            }
            const float d = sdRoundedBox(static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f, cx, cy, hw, hh, rad);
            const float outerCov = smoothCoverage(d, 0.72f);
            if (outerCov <= 0.005f) continue;

            if (borderThick > 0.05f && borderAlpha > 0.01f) {
                const float innerCov = smoothCoverage(d + borderThick, 0.72f);
                const float ringT = std::clamp(1.0f - innerCov, 0.0f, 1.0f);
                const float totalA = outerCov * (fillAlpha * innerCov + borderAlpha * ringT);
                const RgbF col = mixRgb(fillCol, borderCol, ringT);
                blendPixelAA(r, px, py, col, totalA);
            } else {
                blendPixelAA(r, px, py, fillCol, outerCov * fillAlpha);
            }
        }
    }
}

// Smooth anti-aliased horizontal capsule pill (for progress bar and volume tracks)
void drawPillTrackAA(Renderer* r, s32 x, s32 y, s32 w, s32 h, const RgbF& col, float alpha = 1.0f) {
    if (w <= 0 || h <= 0) return;
    const float rad = static_cast<float>(h) * 0.5f;
    const float cx = static_cast<float>(x) + static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(y) + static_cast<float>(h) * 0.5f;
    const float hw = static_cast<float>(w) * 0.5f;
    const float hh = static_cast<float>(h) * 0.5f;

    for (s32 py = y - 1; py <= y + h; ++py) {
        for (s32 px = x - 1; px <= x + w; ++px) {
            const float d = sdRoundedBox(static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f, cx, cy, hw, hh, rad);
            const float cov = smoothCoverage(d, 0.68f);
            if (cov > 0.01f) {
                blendPixelAA(r, px, py, col, cov * alpha);
            }
        }
    }
}

void drawCircleAA(Renderer* r, float cx, float cy, float rad, const RgbF& col, float alpha = 1.0f) {
    const s32 x0 = static_cast<s32>(std::floor(cx - rad - 2.0f));
    const s32 x1 = static_cast<s32>(std::ceil(cx + rad + 2.0f));
    const s32 y0 = static_cast<s32>(std::floor(cy - rad - 2.0f));
    const s32 y1 = static_cast<s32>(std::ceil(cy + rad + 2.0f));
    for (s32 py = y0; py <= y1; ++py) {
        for (s32 px = x0; px <= x1; ++px) {
            const float d = sdCircle(static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f, cx, cy, rad);
            const float cov = smoothCoverage(d, 0.72f);
            if (cov > 0.01f) {
                blendPixelAA(r, px, py, col, cov * alpha);
            }
        }
    }
}

// Single-pass composite SDF circle button (fill + subtle top sheen + smooth ring + optional focus halo).
// Zero stacked-circle staircasing or moire rings!
void drawCircleButtonAA(
    Renderer* r,
    float cx, float cy,
    float innerRad,
    float ringThick,
    float glowWidth,
    const RgbF& fillCol,
    const RgbF& ringCol,
    const RgbF& glowCol,
    bool subtleSheen) {
    const float outerRingR = innerRad + ringThick;
    const float totalR = outerRingR + glowWidth;
    const s32 x0 = static_cast<s32>(std::floor(cx - totalR - 2.0f));
    const s32 x1 = static_cast<s32>(std::ceil(cx + totalR + 2.0f));
    const s32 y0 = static_cast<s32>(std::floor(cy - totalR - 2.0f));
    const s32 y1 = static_cast<s32>(std::ceil(cy + totalR + 2.0f));

    for (s32 py = y0; py <= y1; ++py) {
        const float fpy = static_cast<float>(py) + 0.5f;
        const float ny = std::clamp((fpy - (cy - innerRad)) / std::max(1.0f, innerRad * 2.0f), 0.0f, 1.0f);
        const RgbF shadedFill = subtleSheen
            ? mixRgb(brightenRgb(fillCol, 0.14f), darkenRgb(fillCol, 0.90f), ny)
            : fillCol;

        for (s32 px = x0; px <= x1; ++px) {
            const float fpx = static_cast<float>(px) + 0.5f;
            const float dx = fpx - cx;
            const float dy = fpy - cy;
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist > totalR + 1.5f) continue;

            // 1. Soft focus glow outside ring
            float outAlpha = 0.0f;
            RgbF outRgb = glowCol;
            if (glowWidth > 0.1f && dist < totalR + 0.5f) {
                const float g = std::clamp((totalR - dist) / glowWidth, 0.0f, 1.0f);
                outAlpha = g * g * 0.42f;
            }

            // 2. Crisp anti-aliased ring + interior body
            const float ringCov = smoothCoverage(dist - outerRingR, 0.75f);
            if (ringCov > 0.005f) {
                const float innerCov = smoothCoverage(dist - innerRad, 0.75f);
                const RgbF bodyRgb = mixRgb(ringCol, shadedFill, innerCov);
                // Composite body over soft outer glow cleanly in linear float
                outRgb = mixRgb(outRgb, bodyRgb, ringCov);
                outAlpha = ringCov + outAlpha * (1.0f - ringCov);
            }

            blendPixelAA(r, px, py, outRgb, outAlpha);
        }
    }
}

// Single-pass composite anti-aliased slider thumb knob (accent core + crisp white ring; zero black halo when unfocused)
void drawSliderKnobAA(
    Renderer* r,
    float cx, float cy,
    float coreRad,
    float whiteRingThick,
    bool focused,
    const RgbF& accentCol,
    const RgbF& glowCol) {
    const RgbF white{1.0f, 1.0f, 1.0f};
    const float glowW = focused ? 3.5f : 0.0f;
    const RgbF halo = focused ? glowCol : white;
    drawCircleButtonAA(r, cx, cy, coreRad, whiteRingThick, glowW, accentCol, white, halo, false);
}

// 2x2 RGSS Anti-aliased Play triangle (properly inset for corner rounding so tip never bloats)
void drawPlayIconAA(Renderer* r, float cx, float cy, float size, const RgbF& col) {
    // Optically shifted right (+1.6px) so the triangle's visual centroid sits dead-center inside the circle
    const float ox = cx + 1.6f;
    const float cornerR = 1.30f;
    const float ax = ox - size * 0.44f, ay = cy - size * 0.52f;
    const float bx = ox - size * 0.44f, by = cy + size * 0.52f;
    const float tx = ox + size * 0.54f, ty = cy;

    const s32 x0 = static_cast<s32>(std::floor(ax - cornerR - 2.0f));
    const s32 x1 = static_cast<s32>(std::ceil(tx + cornerR + 2.0f));
    const s32 y0 = static_cast<s32>(std::floor(ay - cornerR - 2.0f));
    const s32 y1 = static_cast<s32>(std::ceil(by + cornerR + 2.0f));

    drawSdfIconSS2x2(r, x0, y0, x1, y1, col, [=](float fpx, float fpy) {
        return sdRoundedTriangle(fpx, fpy, ax, ay, bx, by, tx, ty, cornerR);
    });
}

// 2x2 RGSS Anti-aliased Pause double crisp rounded bars
void drawPauseIconAA(Renderer* r, float cx, float cy, float halfH, const RgbF& col) {
    const float barHW = 2.55f;
    const float gap = 4.95f;
    const float rad = 1.50f;

    const s32 x0 = static_cast<s32>(std::floor(cx - gap - barHW - 2.0f));
    const s32 x1 = static_cast<s32>(std::ceil(cx + gap + barHW + 2.0f));
    const s32 y0 = static_cast<s32>(std::floor(cy - halfH - 2.0f));
    const s32 y1 = static_cast<s32>(std::ceil(cy + halfH + 2.0f));

    drawSdfIconSS2x2(r, x0, y0, x1, y1, col, [=](float fpx, float fpy) {
        const float dL = sdRoundedBox(fpx, fpy, cx - gap, cy, barHW, halfH, rad);
        const float dR = sdRoundedBox(fpx, fpy, cx + gap, cy, barHW, halfH, rad);
        return std::min(dL, dR);
    });
}

// 2x2 RGSS Anti-aliased Previous Track icon (crisp 2.15px gap between bar & inset triangle, exact height parity)
void drawPrevIconAA(Renderer* r, float cx, float cy, const RgbF& col) {
    const float barCx = cx - 6.60f;
    const float barHW = 1.25f, barHH = 6.20f;
    const float triR = 1.05f;
    // Outer bar occupies [cx - 7.85, cx - 5.35]; outer triangle occupies [cx - 3.20, cx + 7.60] -> centered & 2.15px gap!
    const float ax = cx + 6.55f, ay = cy - 5.15f;
    const float bx = cx + 6.55f, by = cy + 5.15f;
    const float tx = cx - 2.15f, ty = cy;

    const s32 x0 = static_cast<s32>(std::floor(cx - 10.5f));
    const s32 x1 = static_cast<s32>(std::ceil(cx + 10.5f));
    const s32 y0 = static_cast<s32>(std::floor(cy - 9.0f));
    const s32 y1 = static_cast<s32>(std::ceil(cy + 9.0f));

    drawSdfIconSS2x2(r, x0, y0, x1, y1, col, [=](float fpx, float fpy) {
        const float dBar = sdRoundedBox(fpx, fpy, barCx, cy, barHW, barHH, 1.05f);
        const float dTri = sdRoundedTriangle(fpx, fpy, ax, ay, bx, by, tx, ty, triR);
        return std::min(dBar, dTri);
    });
}

// 2x2 RGSS Anti-aliased Next Track icon (exact horizontal mirror of Previous Track)
void drawNextIconAA(Renderer* r, float cx, float cy, const RgbF& col) {
    const float barCx = cx + 6.60f;
    const float barHW = 1.25f, barHH = 6.20f;
    const float triR = 1.05f;
    const float ax = cx - 6.55f, ay = cy - 5.15f;
    const float bx = cx - 6.55f, by = cy + 5.15f;
    const float tx = cx + 2.15f, ty = cy;

    const s32 x0 = static_cast<s32>(std::floor(cx - 10.5f));
    const s32 x1 = static_cast<s32>(std::ceil(cx + 10.5f));
    const s32 y0 = static_cast<s32>(std::floor(cy - 9.0f));
    const s32 y1 = static_cast<s32>(std::ceil(cy + 9.0f));

    drawSdfIconSS2x2(r, x0, y0, x1, y1, col, [=](float fpx, float fpy) {
        const float dBar = sdRoundedBox(fpx, fpy, barCx, cy, barHW, barHH, 1.05f);
        const float dTri = sdRoundedTriangle(fpx, fpy, ax, ay, bx, by, tx, ty, triR);
        return std::min(dBar, dTri);
    });
}

// 2x2 RGSS Anti-aliased Speaker icon:
// - Seamless continuous speaker body (rounded rear box + exact height-matched trapezoid flare, ZERO shoulder notch!)
// - Exact Euclidean sdArcRoundCap concentric sound waves with smooth semicircular end-caps (or crisp X mute mark)
void drawSpeakerIconAA(Renderer* r, float x, float cy, const RgbF& col, bool activeWaves) {
    const float waveCx = x + 9.2f;
    const float hornR = 0.72f;
    // Continuous rear body [x+0.8 .. x+4.4] height +-2.15f, seamlessly meeting trapezoid flare [x+3.8 .. x+8.6] +-2.15f -> +-5.45f
    const float trapX[4] = {x + 3.8f, x + 8.6f, x + 8.6f, x + 3.8f};
    const float trapY[4] = {cy - 2.15f, cy - 5.45f, cy + 5.45f, cy + 2.15f};

    const s32 x0 = static_cast<s32>(std::floor(x - 1.5f));
    const s32 x1 = static_cast<s32>(std::ceil(x + 21.0f));
    const s32 y0 = static_cast<s32>(std::floor(cy - 9.5f));
    const s32 y1 = static_cast<s32>(std::ceil(cy + 9.5f));

    drawSdfIconSS2x2(r, x0, y0, x1, y1, col, [=](float fpx, float fpy) {
        const float dRear = sdRoundedBox(fpx, fpy, x + 2.6f, cy, 1.85f + hornR, 2.15f + hornR, 1.15f);
        const float dFlare = sdRoundedConvexPoly(fpx, fpy, trapX, trapY, hornR);
        float d = std::min(dRear, dFlare);

        if (activeWaves) {
            const float dWave1 = sdArcRoundCap(fpx, fpy, waveCx, cy, 4.5f, 0.64f, 0.88f);
            const float dWave2 = sdArcRoundCap(fpx, fpy, waveCx, cy, 8.2f, 0.72f, 0.88f);
            d = std::min(d, std::min(dWave1, dWave2));
        } else {
            // Crisp rounded mute cross on the right when volume == 0
            const float dX1 = sdSegment(fpx, fpy, x + 12.2f, cy - 3.1f, x + 17.6f, cy + 3.1f) - 0.85f;
            const float dX2 = sdSegment(fpx, fpy, x + 12.2f, cy + 3.1f, x + 17.6f, cy - 3.1f) - 0.85f;
            d = std::min(d, std::min(dX1, dX2));
        }
        return d;
    });
}

// Render 48x48 RGBA8888 album cover art with smooth rounded corners + subtle cover-tinted rim
void drawRoundedCoverThumb(
    Renderer* r,
    s32 x,
    s32 y,
    const std::uint8_t* rgba,
    s32 dim,
    float rad,
    Color rimCol) {
    if (!rgba || dim <= 0) return;

    for (s32 py = 0; py < dim; ++py) {
        for (s32 px = 0; px < dim; ++px) {
            const float cx = static_cast<float>(px) + 0.5f;
            const float cy = static_cast<float>(py) + 0.5f;
            const float half = static_cast<float>(dim) * 0.5f;
            const float sdf = sdRoundedBox(cx, cy, half, half, half, half, rad);

            if (sdf > 0.85f) continue;

            const std::size_t idx = (static_cast<std::size_t>(py) * static_cast<std::size_t>(dim) +
                                     static_cast<std::size_t>(px)) * 4;
            u8 pr = static_cast<u8>((rgba[idx + 0] + 8) / 17);
            u8 pg = static_cast<u8>((rgba[idx + 1] + 8) / 17);
            u8 pb = static_cast<u8>((rgba[idx + 2] + 8) / 17);

            // Crisp 1px cover-tinted hairline frame around artwork edge
            if (sdf > -1.05f && sdf <= 0.25f) {
                pr = static_cast<u8>((static_cast<int>(pr) * 2 + static_cast<int>(rimCol.r)) / 3);
                pg = static_cast<u8>((static_cast<int>(pg) * 2 + static_cast<int>(rimCol.g)) / 3);
                pb = static_cast<u8>((static_cast<int>(pb) * 2 + static_cast<int>(rimCol.b)) / 3);
            }

            const float cov = smoothCoverage(sdf, 0.72f);
            const u8 pa = static_cast<u8>(std::clamp(static_cast<int>(std::lround(cov * 15.0f)), 0, 15));
            if (pa == 0) continue;
            if (pa == 0xF) {
                r->setPixel(x + px, y + py, Color{pr, pg, pb, 0xF});
            } else {
                r->setPixelBlendSrc(x + px, y + py, Color{pr, pg, pb, pa});
            }
        }
    }
}

// Shared IPC + cover thumbnail + dynamic accent color state inside FoliaNX.ovl
struct SharedOvlState {
    folia::BgIpcClient ipc;
    folia::BgStatus status{};
    bool connected = false;

    std::uint32_t coverRev = 0;
    bool hasCoverArt = false;
    std::array<std::uint8_t, folia::kBgCoverBytes> coverRgba{};

    RgbF curAccent{0.46f, 0.44f, 0.92f};
    RgbF curHighlight{0.68f, 0.72f, 0.98f};
    bool colorInitialized = false;

    std::chrono::steady_clock::time_point lastPoll{};
    std::chrono::steady_clock::time_point lastReconnect{};

    void syncCoverIfNeeded() {
        if (!connected) {
            hasCoverArt = false;
            coverRev = 0;
            return;
        }
        if (status.hasCoverArt == 0) {
            hasCoverArt = false;
            coverRev = status.coverRevision;
            return;
        }
        if (status.coverRevision != coverRev || !hasCoverArt) {
            std::uint32_t fetchedRev = 0;
            bool fetchedOk = false;
            if (ipc.getCoverArt(coverRgba.data(), coverRgba.size(), fetchedRev, fetchedOk)) {
                coverRev = fetchedRev;
                hasCoverArt = fetchedOk;
            }
        }
    }

    void updateDynamicTheme() {
        RgbF targetAcc = sourceDefaultAccent(status.sourceId);
        RgbF targetHi = brightenRgb(targetAcc, 0.38f);

        if (connected && status.hasCoverArt != 0 &&
            (status.accentR != 0 || status.accentG != 0 || status.accentB != 0)) {
            targetAcc = {
                static_cast<float>(status.accentR) / 255.0f,
                static_cast<float>(status.accentG) / 255.0f,
                static_cast<float>(status.accentB) / 255.0f,
            };
            const float lum = rgbLum(targetAcc);
            if (lum < 0.32f) {
                targetAcc = brightenRgb(targetAcc, 0.35f);
            }
            if (status.accentSubR != 0 || status.accentSubG != 0 || status.accentSubB != 0) {
                targetHi = {
                    static_cast<float>(status.accentSubR) / 255.0f,
                    static_cast<float>(status.accentSubG) / 255.0f,
                    static_cast<float>(status.accentSubB) / 255.0f,
                };
                if (rgbLum(targetHi) < 0.48f) {
                    targetHi = brightenRgb(targetAcc, 0.38f);
                }
            } else {
                targetHi = brightenRgb(targetAcc, 0.38f);
            }
        }

        if (!colorInitialized) {
            curAccent = targetAcc;
            curHighlight = targetHi;
            colorInitialized = true;
        } else {
            curAccent = mixRgb(curAccent, targetAcc, 0.16f);
            curHighlight = mixRgb(curHighlight, targetHi, 0.16f);
        }
    }

    void ensurePoll(int intervalMs = 150) {
        const auto now = std::chrono::steady_clock::now();
        if (!connected) {
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastReconnect).count() >= 1000) {
                lastReconnect = now;
                connected = ipc.connect();
                if (connected) {
                    if (!ipc.getStatus(status)) {
                        connected = false;
                    } else {
                        syncCoverIfNeeded();
                    }
                    lastPoll = now;
                }
            }
            updateDynamicTheme();
            return;
        }
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPoll).count() >= intervalMs) {
            lastPoll = now;
            if (!ipc.getStatus(status)) {
                connected = false;
                hasCoverArt = false;
            } else {
                syncCoverIfNeeded();
            }
        }
        updateDynamicTheme();
    }
};

SharedOvlState g_ovl;

std::string fmtTime(double sec) {
    int s = static_cast<int>(std::max(0.0, sec));
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", s / 60, s % 60);
    return buf;
}

std::string truncateUtf8(const std::string& s, std::size_t maxChars) {
    std::size_t count = 0;
    std::size_t i = 0;
    while (i < s.size() && count < maxChars) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (i + step > s.size()) break;
        i += step;
        ++count;
    }
    if (i < s.size()) return s.substr(0, i) + "...";
    return s;
}

const char* sourceBadgeText(std::uint8_t srcId) {
    switch (static_cast<folia::SourceId>(srcId)) {
        case folia::SourceId::Netease:   return "云";
        case folia::SourceId::QQ:        return "Q";
        case folia::SourceId::Navidrome: return "N";
        case folia::SourceId::Local:
        default:                         return "SD";
    }
}

const char* loopModeLabel(std::uint8_t mode) {
    switch (static_cast<folia::BgLoopMode>(mode)) {
        case folia::BgLoopMode::One:     return "单曲循环";
        case folia::BgLoopMode::Shuffle: return "随机播放";
        case folia::BgLoopMode::All:
        default:                         return "列表循环";
    }
}

std::uint32_t stepCacheLimitMb(std::uint32_t currentMb, int dir) {
    static constexpr std::uint32_t kTiers[] = {0, 256, 512, 1024, 2048, 4096, 8192, 0xFFFFu};
    constexpr int kCount = static_cast<int>(sizeof(kTiers) / sizeof(kTiers[0]));
    int idx = 2; // Default 512 MB
    for (int i = 0; i < kCount; ++i) {
        if (kTiers[i] == currentMb) {
            idx = i;
            break;
        }
    }
    idx = (idx + dir + kCount) % kCount;
    return kTiers[idx];
}

std::string formatCacheLimitSummary(std::uint32_t limitMb, std::uint32_t usedMb) {
    if (limitMb == 0) return "已关闭";
    char buf[48];
    if (limitMb >= 0xFFFFu) {
        std::snprintf(buf, sizeof(buf), "无限制 (已用 %uM)", usedMb);
    } else if (limitMb >= 1024 && (limitMb % 1024) == 0) {
        std::snprintf(buf, sizeof(buf), "%uGB (已用 %uM)", limitMb / 1024, usedMb);
    } else {
        std::snprintf(buf, sizeof(buf), "%uMB (已用 %uM)", limitMb, usedMb);
    }
    return buf;
}

// ============================================================================
// Main FoliaNX Tesla / Ultrahand Control Panel (448 x 720, standard stable layer)
// ============================================================================
class FoliaMainGui final : public tsl::Gui {
public:
    enum FocusRow : int {
        RowDeck = 0,       // Progress bar + Prev / Play / Next deck
        RowMusicVol = 1,   // Music volume slider (0..100%)
        RowGameVol = 2,    // Game volume slider (0..100%)
        RowLoopMode = 3,   // Loop mode: All / One / Shuffle
        RowCacheLimit = 4, // Audio disk cache cap (Off / 256M / 512M / 1G / 2G / 4G)
        RowLoadLocal = 5,  // Quick-load sdmc:/music
        RowCount = 6,
    };

    tsl::elm::Element* createUI() override {
        return new tsl::elm::CustomDrawer([this](Renderer* r, s32 /*x*/, s32 /*y*/, s32 /*w*/, s32 /*h*/) {
            // Solid obsidian Tesla panel background
            r->fillScreen(Color{0x0, 0x0, 0x0, 0xE});

            const auto& st = g_ovl.status;
            const RgbF accF = g_ovl.curAccent;
            const RgbF hiF  = g_ovl.curHighlight;
            const RgbF brightF  = brightenRgb(accF, 0.30f);
            const RgbF trackBgF = mixRgb({0.20f, 0.21f, 0.26f}, accF, 0.16f);
            const RgbF btnBgF   = {0.21f, 0.22f, 0.27f};
            const RgbF btnTintF = mixRgb({0.18f, 0.19f, 0.24f}, accF, 0.26f);
            const RgbF srcF     = sourceDefaultAccent(st.sourceId);
            const RgbF tealF    = {0.16f, 0.85f, 0.72f};
            const RgbF cardBgF  = {0.08f, 0.085f, 0.13f};
            const RgbF focusBgF = mixRgb({0.07f, 0.08f, 0.12f}, accF, 0.14f);
            const RgbF whiteF   = {1.0f, 1.0f, 1.0f};
            const RgbF subIconF = {0.65f, 0.68f, 0.74f};

            const Color dynAccent    = rgbToTsl(accF);
            const Color dynHighlight = rgbToTsl(hiF);
            const Color teal         = rgbToTsl(tealF);
            const Color white{0xF, 0xF, 0xF, 0xF};
            const Color subText{0x9, 0xA, 0xB, 0xF};
            const Color dimText{0x6, 0x7, 0x8, 0xF};

            // High-contrast glyph color on the dynamic-colored Play/Pause button
            const RgbF playIconF = (rgbLum(accF) > 0.72f) ? RgbF{0.08f, 0.08f, 0.12f} : whiteF;

            // 1. Header: Anti-aliased 48x48 album cover (or fallback platform badge) before platform name
            const s32 artX = 20, artY = 18, artDim = static_cast<s32>(folia::kBgCoverDim);
            if (g_ovl.connected && g_ovl.hasCoverArt) {
                drawRoundedCoverThumb(r, artX, artY, g_ovl.coverRgba.data(), artDim, 10.0f, dynHighlight);
            } else {
                drawRoundedCardAA(r, artX, artY, artDim, artDim, 10.0f, srcF, 1.0f, 0.0f, srcF);
                const char* badge = sourceBadgeText(st.sourceId);
                const auto [bw, bh] = r->drawString(badge, false, 0, 0, 22.0f, tsl::style::color::ColorTransparent);
                (void)bh;
                r->drawString(badge, false, artX + artDim / 2 - static_cast<s32>(bw) / 2, artY + 31, 22.0f, white);
            }

            const char* srcTitle = g_ovl.connected
                ? folia::sourceDisplayName(static_cast<folia::SourceId>(st.sourceId))
                : "浮叶音乐 后台";
            r->drawString(srcTitle, false, 80, 42, 23.0f, white);

            // Anti-aliased platform accent dot + subtitle
            drawCircleAA(r, 85.0f, 58.0f, 3.8f, srcF, 1.0f);
            std::string subHdr = "后台播放器";
            if (g_ovl.connected && st.queueCount > 0) {
                const auto q = static_cast<folia::AudioQuality>(std::clamp<int>(st.audioQuality, 0, 4));
                subHdr += std::string(" · ") + folia::audioQualityLabel(q);
            }
            r->drawString(subHdr.c_str(), false, 95, 64, 14.0f, subText);

            if (!g_ovl.connected) {
                drawRoundedCardAA(r, 20, 96, 408, 156, 12.0f, cardBgF, 0.92f, 2.0f, {0.92f, 0.28f, 0.30f});
                r->drawString("未检测到后台模块 (folia-sys)", false, 36, 134, 20.0f, white);
                r->drawString("请在 Ultrahand「系统模块」中开启", false, 36, 168, 16.0f, subText);
                r->drawString("「浮叶音乐 后台播放」后自动连接。", false, 36, 194, 16.0f, subText);
                r->drawString("TitleID: 42000000000F011A", false, 36, 228, 14.0f, dimText);

                r->drawRect(18, 656, 412, 1, Color{0x3, 0x3, 0x4, 0xF});
                r->drawString("\uE0E1 返回", false, 26, 694, 20.0f, white);
                return;
            }

            // Song title & live network/cache metadata line
            const std::string title = st.title[0] ? truncateUtf8(st.title, 18) : "尚未播放曲目";
            r->drawString(title.c_str(), false, 22, 104, 23.0f, white);

            const auto pst = static_cast<folia::BgPlayState>(st.playState);
            const auto nst = static_cast<folia::BgNetState>(st.netState);
            std::string stateLabel = "空闲";
            Color metaCol = subText;
            if (nst == folia::BgNetState::NetError) {
                stateLabel = "网络异常 · 按A重试";
                metaCol = Color{0xF, 0x5, 0x5, 0xF};
            } else if (nst == folia::BgNetState::StreamError) {
                // Show the real non-network cause (VIP/copyright/format) from statusMessage
                stateLabel = st.statusMessage[0] ? truncateUtf8(st.statusMessage, 16) : "无法播放 · 按A重试";
                metaCol = Color{0xF, 0x5, 0x5, 0xF};
            } else if (pst == folia::BgPlayState::Error) {
                stateLabel = st.statusMessage[0] ? truncateUtf8(st.statusMessage, 16) : "播放失败 · 按A重试";
                metaCol = Color{0xF, 0x5, 0x5, 0xF};
            } else if (nst == folia::BgNetState::RefreshingUrl) {
                stateLabel = "刷新直链中...";
                metaCol = Color{0xF, 0xA, 0x4, 0xF};
            } else if (nst == folia::BgNetState::Reconnecting) {
                char rb[32];
                if (st.retryCount > 0) std::snprintf(rb, sizeof(rb), "重连中(%u/4)", std::min<unsigned>(st.retryCount, 4u));
                else std::snprintf(rb, sizeof(rb), "重连中...");
                stateLabel = rb;
                metaCol = Color{0xF, 0xA, 0x4, 0xF};
            } else if (nst == folia::BgNetState::ResolvingUrl) {
                stateLabel = "解析直链中...";
                metaCol = Color{0xF, 0xC, 0x5, 0xF};
            } else if (nst == folia::BgNetState::Connecting) {
                stateLabel = "连接中...";
                metaCol = Color{0xF, 0xC, 0x5, 0xF};
            } else if (nst == folia::BgNetState::Buffering ||
                       (nst == folia::BgNetState::Streaming && (st.netSpeedKBps > 0 || st.bufferPercent < 100))) {
                char bb[48];
                if (st.netSpeedKBps > 0) {
                    std::snprintf(bb, sizeof(bb), "缓存 %u%% · %uKB/s", st.bufferPercent, st.netSpeedKBps);
                } else if (st.bufferPercent > 0) {
                    std::snprintf(bb, sizeof(bb), "缓存 %u%%", st.bufferPercent);
                } else {
                    std::snprintf(bb, sizeof(bb), "缓存中...");
                }
                stateLabel = bb;
                metaCol = Color{0xF, 0xD, 0x6, 0xF};
            } else if (pst == folia::BgPlayState::Playing) {
                if (nst == folia::BgNetState::CachedLocal) {
                    stateLabel = "缓存直播";
                    metaCol = Color{0x5, 0xE, 0x9, 0xF};
                } else {
                    stateLabel = "正在播放";
                }
            } else if (pst == folia::BgPlayState::Paused) {
                stateLabel = "已暂停";
            } else if (pst == folia::BgPlayState::Loading) {
                stateLabel = "缓冲中...";
                metaCol = Color{0xF, 0xD, 0x6, 0xF};
            }

            char metaBuf[160];
            if (st.queueCount > 0 && st.queueIndex >= 0) {
                std::snprintf(metaBuf, sizeof(metaBuf), "%s · %d/%d · %s",
                              st.artist[0] ? truncateUtf8(st.artist, 8).c_str() : "未知歌手",
                              st.queueIndex + 1, st.queueCount, stateLabel.c_str());
            } else {
                std::snprintf(metaBuf, sizeof(metaBuf), "%s", st.statusMessage[0] ? st.statusMessage : stateLabel.c_str());
            }
            r->drawString(truncateUtf8(metaBuf, 28).c_str(), false, 22, 130, 15.0f, metaCol);

            // 2. Anti-Aliased Rounded Transport Control Deck (seamless rounded border!)
            const s32 deckX = 20, deckY = 152, deckW = 408, deckH = 178;
            drawRoundedCardAA(
                r, deckX, deckY, deckW, deckH, 13.0f,
                cardBgF, 0.90f,
                (focusRow_ == RowDeck) ? 2.4f : 1.2f,
                (focusRow_ == RowDeck) ? hiF : trackBgF,
                (focusRow_ == RowDeck) ? 0.95f : 0.70f);

            // Time labels & silky anti-aliased pill progress bar
            const std::string posStr = fmtTime(st.positionSec);
            const std::string durStr = fmtTime(st.durationSec);
            r->drawString(posStr.c_str(), false, deckX + 18, deckY + 32, 15.0f, subText);
            const auto [dw, dh] = r->drawString(durStr.c_str(), false, 0, 0, 15.0f, tsl::style::color::ColorTransparent);
            (void)dh;
            r->drawString(durStr.c_str(), false, deckX + deckW - 18 - static_cast<s32>(dw), deckY + 32, 15.0f, subText);

            const s32 barX = deckX + 18, barY = deckY + 48, barW = deckW - 36;
            const double frac = (st.durationSec > 0.5) ? std::clamp(st.positionSec / st.durationSec, 0.0, 1.0) : 0.0;
            const s32 fillW = static_cast<s32>(barW * frac);
            drawPillTrackAA(r, barX, barY, barW, 6, trackBgF, 0.95f);
            if (fillW > 0) {
                drawPillTrackAA(r, barX, barY, std::max<s32>(fillW, 6), 6, accF, 1.0f);
            }

            const bool seekFocused = (focusRow_ == RowDeck && deckSubIdx_ == 3);
            drawSliderKnobAA(
                r,
                static_cast<float>(barX + fillW), static_cast<float>(barY) + 3.0f,
                seekFocused ? 4.4f : 3.6f,
                seekFocused ? 3.4f : 2.8f,
                seekFocused,
                accF, hiF);

            // Prev / Play-Pause / Next single-pass SDF anti-aliased buttons & vector icons
            const float btnY = static_cast<float>(deckY + 104);
            const float prevCx = static_cast<float>(deckX + 78);
            const float playCx = static_cast<float>(deckX + deckW / 2);
            const float nextCx = static_cast<float>(deckX + deckW - 78);

            const bool prevSel = (focusRow_ == RowDeck && deckSubIdx_ == 0);
            const bool playSel = (focusRow_ == RowDeck && deckSubIdx_ == 1);
            const bool nextSel = (focusRow_ == RowDeck && deckSubIdx_ == 2);

            drawCircleButtonAA(
                r, prevCx, btnY,
                21.5f, prevSel ? 2.2f : 1.0f, prevSel ? 3.5f : 0.0f,
                prevSel ? btnTintF : btnBgF,
                prevSel ? hiF : brightenRgb(btnBgF, 0.12f),
                hiF, false);
            drawPrevIconAA(r, prevCx, btnY, whiteF);
            r->drawString("上一首", false, static_cast<s32>(prevCx) - 22, static_cast<s32>(btnY) + 42, 14.0f, prevSel ? white : subText);

            // Center Play/Pause button: single-pass clean solid circle + smooth focus halo (zero 4-bit RGBA4444 banding)
            drawCircleButtonAA(
                r, playCx, btnY,
                27.5f, playSel ? 2.5f : 1.4f, playSel ? 4.5f : 1.5f,
                accF,
                playSel ? whiteF : brightF,
                hiF, false);
            if (pst == folia::BgPlayState::Playing) {
                drawPauseIconAA(r, playCx, btnY, 9.5f, playIconF);
            } else {
                drawPlayIconAA(r, playCx, btnY, 15.5f, playIconF);
            }
            const char* ppText = (pst == folia::BgPlayState::Playing) ? "暂停" : "播放";
            r->drawString(ppText, false, static_cast<s32>(playCx) - 15, static_cast<s32>(btnY) + 44, 14.0f, playSel ? white : subText);

            drawCircleButtonAA(
                r, nextCx, btnY,
                21.5f, nextSel ? 2.2f : 1.0f, nextSel ? 3.5f : 0.0f,
                nextSel ? btnTintF : btnBgF,
                nextSel ? hiF : brightenRgb(btnBgF, 0.12f),
                hiF, false);
            drawNextIconAA(r, nextCx, btnY, whiteF);
            r->drawString("下一首", false, static_cast<s32>(nextCx) - 22, static_cast<s32>(btnY) + 42, 14.0f, nextSel ? white : subText);

            const char* deckHint = seekFocused
                ? "←/→ 快退/快进 10 秒 · ↑/↓ 切焦点"
                : "←/→ 选按钮 · Y 调进度 · A 确认";
            r->drawString(deckHint, false, deckX + 74, deckY + deckH - 10, 12.5f, dimText);

            // 3. Volume Mixing Section (音乐音量 follows dynamic cover color; 游戏音量 uses Switch teal)
            const s32 secY = 352;
            drawPillTrackAA(r, 22, secY - 14, 4, 18, accF, 1.0f);
            r->drawString("音量混合", false, 34, secY + 2, 16.0f, subText);

            auto drawVolumeRow = [&](s32 ry, const char* label, float val, bool focused, bool available, const RgbF& barF, Color txtCol) {
                if (focused) {
                    drawRoundedCardAA(r, 20, ry, 408, 62, 10.0f, focusBgF, 0.90f, 2.0f, hiF, 0.92f);
                }
                drawSpeakerIconAA(r, 31.0f, static_cast<float>(ry + 32), focused ? whiteF : subIconF, val > 0.01f);
                r->drawString(label, false, 64, ry + 25, 17.0f, white);

                char pct[32];
                if (!available) {
                    std::snprintf(pct, sizeof(pct), "%d%% (待进入游戏)", static_cast<int>(std::round(val * 100.0f)));
                } else {
                    std::snprintf(pct, sizeof(pct), "%d%%", static_cast<int>(std::round(val * 100.0f)));
                }
                const auto [pw, ph] = r->drawString(pct, false, 0, 0, 16.0f, tsl::style::color::ColorTransparent);
                (void)ph;
                r->drawString(pct, false, 412 - static_cast<s32>(pw), ry + 25, 16.0f, available ? txtCol : dimText);

                const s32 sx = 64, sy = ry + 43, sw = 348;
                const s32 fw = static_cast<s32>(std::clamp(val, 0.0f, 1.0f) * sw);
                drawPillTrackAA(r, sx, sy, sw, 6, {0.22f, 0.23f, 0.28f}, 0.95f);
                if (fw > 0) drawPillTrackAA(r, sx, sy, std::max<s32>(fw, 6), 6, barF, 1.0f);
                drawSliderKnobAA(
                    r,
                    static_cast<float>(sx + fw), static_cast<float>(sy) + 3.0f,
                    focused ? 4.0f : 3.2f,
                    focused ? 3.2f : 2.6f,
                    focused,
                    barF, hiF);
            };

            drawVolumeRow(366, "音乐音量", st.musicVolume, focusRow_ == RowMusicVol, true, accF, dynAccent);
            drawVolumeRow(436, "游戏音量", st.gameVolume, focusRow_ == RowGameVol,
                          st.gameAudioAvailable != 0 || st.gameVolume >= 0.0f, tealF, teal);

            // 4. Loop Mode, Audio Cache Cap & Local Quick-Load rows
            auto drawSimpleRow = [&](s32 ry, const char* leftTxt, const char* rightTxt, bool focused) {
                if (focused) {
                    drawRoundedCardAA(r, 20, ry, 408, 44, 10.0f, focusBgF, 0.90f, 2.0f, hiF, 0.92f);
                }
                r->drawString(leftTxt, false, 32, ry + 29, 17.0f, white);
                const auto [rw, rh] = r->drawString(rightTxt, false, 0, 0, 15.5f, tsl::style::color::ColorTransparent);
                (void)rh;
                r->drawString(rightTxt, false, 412 - static_cast<s32>(rw), ry + 29, 15.5f, dynHighlight);
            };

            const std::string cacheText = formatCacheLimitSummary(st.cacheLimitMb, st.cacheUsedMb);
            drawSimpleRow(508, "播放模式", loopModeLabel(st.loopMode), focusRow_ == RowLoopMode);
            drawSimpleRow(557, "音频缓存上限", cacheText.c_str(), focusRow_ == RowCacheLimit);
            drawSimpleRow(606, "载入本地曲库", "sdmc:/music", focusRow_ == RowLoadLocal);

            // Footer
            r->drawRect(18, 656, 412, 1, Color{0x3, 0x3, 0x4, 0xF});
            r->drawString("\uE0E1 返回   \uE0E0 确认   \uE0E2 切歌   \uE0E3 进度", false, 24, 694, 18.0f, white);
        });
    }

    void update() override {
        g_ovl.ensurePoll(160);
    }

    bool handleInput(u64 keysDown, u64 /*keysHeld*/, const HidTouchState& touchPos, JoystickPosition /*left*/, JoystickPosition /*right*/) override {
        if (keysDown & HidNpadButton_B) {
            tsl::goBack();
            return true;
        }
        if (!g_ovl.connected) {
            return true;
        }

        // Direct touch support for progress bar, Prev/Play/Next, volume sliders & action rows
        const bool touching = (touchPos.diameter_x > 0 || touchPos.x > 0 || touchPos.y > 0);
        if (touching && !wasTouching_ && touchPos.x < 448) {
            const s32 tx = static_cast<s32>(touchPos.x);
            const s32 ty = static_cast<s32>(touchPos.y);
            if (ty >= 186 && ty <= 220 && tx >= 34 && tx <= 414 && g_ovl.status.durationSec > 1.0) {
                const double frac = std::clamp(static_cast<double>(tx - 38) / 372.0, 0.0, 1.0);
                const double target = frac * g_ovl.status.durationSec;
                g_ovl.status.positionSec = target;
                g_ovl.ipc.seekSeconds(target);
                g_ovl.lastPoll = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
                wasTouching_ = true;
                return true;
            }
            if (ty >= 220 && ty <= 306) {
                focusRow_ = RowDeck;
                if (tx < 156) { deckSubIdx_ = 0; g_ovl.ipc.prevTrack(); }
                else if (tx > 292) { deckSubIdx_ = 2; g_ovl.ipc.nextTrack(); }
                else { deckSubIdx_ = 1; g_ovl.ipc.playPause(); }
                g_ovl.lastPoll = {};
                wasTouching_ = true;
                return true;
            }
            if (ty >= 366 && ty <= 428 && tx >= 56 && tx <= 420) {
                focusRow_ = RowMusicVol;
                const float v = std::clamp(static_cast<float>(tx - 64) / 348.0f, 0.0f, 1.0f);
                g_ovl.status.musicVolume = v;
                g_ovl.ipc.setMusicVolume(v);
                wasTouching_ = true;
                return true;
            }
            if (ty >= 436 && ty <= 498 && tx >= 56 && tx <= 420) {
                focusRow_ = RowGameVol;
                const float v = std::clamp(static_cast<float>(tx - 64) / 348.0f, 0.0f, 1.0f);
                g_ovl.status.gameVolume = v;
                g_ovl.ipc.setGameVolume(v);
                wasTouching_ = true;
                return true;
            }
            if (ty >= 508 && ty <= 552) {
                focusRow_ = RowLoopMode;
                const int nextMode = (static_cast<int>(g_ovl.status.loopMode) + 1) % 3;
                g_ovl.status.loopMode = static_cast<std::uint8_t>(nextMode);
                g_ovl.ipc.setLoopMode(static_cast<folia::BgLoopMode>(nextMode));
                wasTouching_ = true;
                return true;
            }
            if (ty >= 557 && ty <= 601) {
                focusRow_ = RowCacheLimit;
                const std::uint32_t nextCap = stepCacheLimitMb(g_ovl.status.cacheLimitMb, 1);
                g_ovl.status.cacheLimitMb = nextCap;
                g_ovl.ipc.setCacheLimitMb(nextCap);
                wasTouching_ = true;
                return true;
            }
            if (ty >= 606 && ty <= 650) {
                focusRow_ = RowLoadLocal;
                g_ovl.ipc.loadLocalLibraryAndPlay();
                g_ovl.lastPoll = {};
                wasTouching_ = true;
                return true;
            }
        }
        wasTouching_ = touching;

        if (keysDown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
            if (focusRow_ == RowDeck && deckSubIdx_ != 3) {
                deckSubIdx_ = 3; // Move up onto progress bar
            } else {
                focusRow_ = (focusRow_ - 1 + RowCount) % RowCount;
                if (focusRow_ == RowDeck) deckSubIdx_ = 1;
            }
            return true;
        }
        if (keysDown & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
            if (focusRow_ == RowDeck && deckSubIdx_ == 3) {
                deckSubIdx_ = 1; // Move down from progress bar to Play button
            } else {
                focusRow_ = (focusRow_ + 1) % RowCount;
                if (focusRow_ == RowDeck) deckSubIdx_ = 1;
            }
            return true;
        }

        const bool leftPressed  = (keysDown & (HidNpadButton_Left | HidNpadButton_StickLLeft)) != 0;
        const bool rightPressed = (keysDown & (HidNpadButton_Right | HidNpadButton_StickLRight)) != 0;

        if (leftPressed || rightPressed) {
            const int dir = rightPressed ? 1 : -1;
            if (focusRow_ == RowDeck) {
                if (deckSubIdx_ == 3) {
                    const double dur = g_ovl.status.durationSec;
                    const double next = std::clamp(g_ovl.status.positionSec + dir * 10.0, 0.0, dur > 0.5 ? dur - 0.5 : 36000.0);
                    g_ovl.status.positionSec = next;
                    g_ovl.ipc.seekSeconds(next);
                    g_ovl.lastPoll = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
                } else {
                    deckSubIdx_ = std::clamp(deckSubIdx_ + dir, 0, 2);
                }
            } else if (focusRow_ == RowMusicVol) {
                const float v = std::clamp(std::round((g_ovl.status.musicVolume + dir * 0.05f) * 20.0f) / 20.0f, 0.0f, 1.0f);
                g_ovl.status.musicVolume = v;
                g_ovl.ipc.setMusicVolume(v);
            } else if (focusRow_ == RowGameVol) {
                const float v = std::clamp(std::round((g_ovl.status.gameVolume + dir * 0.05f) * 20.0f) / 20.0f, 0.0f, 1.0f);
                g_ovl.status.gameVolume = v;
                g_ovl.ipc.setGameVolume(v);
            } else if (focusRow_ == RowLoopMode) {
                const int nextMode = (static_cast<int>(g_ovl.status.loopMode) + dir + 3) % 3;
                g_ovl.status.loopMode = static_cast<std::uint8_t>(nextMode);
                g_ovl.ipc.setLoopMode(static_cast<folia::BgLoopMode>(nextMode));
            } else if (focusRow_ == RowCacheLimit) {
                const std::uint32_t nextCap = stepCacheLimitMb(g_ovl.status.cacheLimitMb, dir);
                g_ovl.status.cacheLimitMb = nextCap;
                g_ovl.ipc.setCacheLimitMb(nextCap);
            }
            return true;
        }

        if (keysDown & HidNpadButton_Y) {
            focusRow_ = RowDeck;
            deckSubIdx_ = (deckSubIdx_ == 3) ? 1 : 3;
            return true;
        }
        if (keysDown & HidNpadButton_X) {
            g_ovl.ipc.nextTrack();
            g_ovl.lastPoll = {};
            return true;
        }

        if (keysDown & HidNpadButton_A) {
            if (focusRow_ == RowDeck) {
                if (deckSubIdx_ == 0) g_ovl.ipc.prevTrack();
                else if (deckSubIdx_ == 1) g_ovl.ipc.playPause();
                else if (deckSubIdx_ == 2) g_ovl.ipc.nextTrack();
                else g_ovl.ipc.playPause();
                g_ovl.lastPoll = {};
            } else if (focusRow_ == RowLoopMode) {
                const int nextMode = (static_cast<int>(g_ovl.status.loopMode) + 1) % 3;
                g_ovl.status.loopMode = static_cast<std::uint8_t>(nextMode);
                g_ovl.ipc.setLoopMode(static_cast<folia::BgLoopMode>(nextMode));
            } else if (focusRow_ == RowCacheLimit) {
                const std::uint32_t nextCap = stepCacheLimitMb(g_ovl.status.cacheLimitMb, 1);
                g_ovl.status.cacheLimitMb = nextCap;
                g_ovl.ipc.setCacheLimitMb(nextCap);
            } else if (focusRow_ == RowLoadLocal) {
                g_ovl.ipc.loadLocalLibraryAndPlay();
                g_ovl.lastPoll = {};
            }
            return true;
        }

        return true;
    }

private:
    int focusRow_ = RowDeck;
    int deckSubIdx_ = 1; // 0=Prev, 1=Play/Pause, 2=Next, 3=ProgressBar
    bool wasTouching_ = false;
};

class FoliaOverlay final : public tsl::Overlay {
public:
    void initServices() override {
        g_ovl.connected = g_ovl.ipc.connect();
        if (g_ovl.connected) {
            if (g_ovl.ipc.getStatus(g_ovl.status)) {
                g_ovl.syncCoverIfNeeded();
            }
            g_ovl.updateDynamicTheme();
        }
    }

    void exitServices() override {
        g_ovl.ipc.disconnect();
        g_ovl.connected = false;
        g_ovl.hasCoverArt = false;
    }

    void onShow() override {
        g_ovl.lastPoll = {};
        g_ovl.ensurePoll(0);
    }

    void onHide() override {}

    std::unique_ptr<tsl::Gui> loadInitialGui() override {
        return initially<FoliaMainGui>();
    }
};

} // namespace

int main(int argc, char** argv) {
    TeslaFPS = 30;
    return tsl::loop<FoliaOverlay>(argc, argv);
}
