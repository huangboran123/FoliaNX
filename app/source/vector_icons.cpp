#include "folia/app/vector_icons.hpp"

#include <algorithm>
#include <cmath>

namespace folia::app {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = kPi * 2.0f;

void traceIconPath(NVGcontext* vg, FoliaIcon icon, float r) {
    switch (icon) {
        case FoliaIcon::Star: {
            for (int i = 0; i < 10; ++i) {
                const float rad = (i % 2 == 0) ? r : r * 0.44f;
                const float a = -kPi * 0.5f + static_cast<float>(i) * (kPi / 5.0f);
                if (i == 0) nvgMoveTo(vg, std::cos(a) * rad, std::sin(a) * rad);
                else nvgLineTo(vg, std::cos(a) * rad, std::sin(a) * rad);
            }
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Sparkles: {
            const float p = r * 0.18f;
            nvgMoveTo(vg, 0.0f, -r);
            nvgQuadTo(vg, p, -p, r, 0.0f);
            nvgQuadTo(vg, p, p, 0.0f, r);
            nvgQuadTo(vg, -p, p, -r, 0.0f);
            nvgQuadTo(vg, -p, -p, 0.0f, -r);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Moon: {
            nvgArc(vg, 0.0f, 0.0f, r * 0.88f, -0.35f, kPi * 1.15f, NVG_CW);
            nvgQuadTo(vg, -r * 0.15f, -r * 0.05f, std::cos(-0.35f) * r * 0.88f, std::sin(-0.35f) * r * 0.88f);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Sun: {
            nvgCircle(vg, 0.0f, 0.0f, r * 0.42f);
            for (int i = 0; i < 8; ++i) {
                const float a = static_cast<float>(i) * (kTwoPi / 8.0f);
                nvgMoveTo(vg, std::cos(a) * r * 0.64f, std::sin(a) * r * 0.64f);
                nvgLineTo(vg, std::cos(a) * r * 0.96f, std::sin(a) * r * 0.96f);
            }
            break;
        }
        case FoliaIcon::Cloud: {
            nvgMoveTo(vg, -r * 0.55f, r * 0.45f);
            nvgLineTo(vg, r * 0.55f, r * 0.45f);
            nvgBezierTo(vg, r * 0.98f, r * 0.45f, r * 0.98f, -r * 0.18f, r * 0.48f, -r * 0.18f);
            nvgBezierTo(vg, r * 0.45f, -r * 0.78f, -r * 0.35f, -r * 0.78f, -r * 0.42f, -r * 0.18f);
            nvgBezierTo(vg, -r * 0.95f, -r * 0.18f, -r * 0.95f, r * 0.45f, -r * 0.55f, r * 0.45f);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Heart: {
            nvgMoveTo(vg, 0.0f, r * 0.82f);
            nvgBezierTo(vg, -r * 1.15f, r * 0.08f, -r * 0.92f, -r * 0.88f, 0.0f, -r * 0.38f);
            nvgBezierTo(vg, r * 0.92f, -r * 0.88f, r * 1.15f, r * 0.08f, 0.0f, r * 0.82f);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Music: {
            nvgEllipse(vg, -r * 0.36f, r * 0.52f, r * 0.24f, r * 0.17f);
            nvgEllipse(vg, r * 0.36f, r * 0.36f, r * 0.24f, r * 0.17f);
            nvgMoveTo(vg, -r * 0.12f, r * 0.48f);
            nvgLineTo(vg, -r * 0.12f, -r * 0.54f);
            nvgLineTo(vg, r * 0.60f, -r * 0.72f);
            nvgLineTo(vg, r * 0.60f, r * 0.32f);
            break;
        }
        case FoliaIcon::Compass: {
            nvgCircle(vg, 0.0f, 0.0f, r * 0.88f);
            nvgMoveTo(vg, 0.0f, -r * 0.56f);
            nvgLineTo(vg, r * 0.22f, 0.0f);
            nvgLineTo(vg, 0.0f, r * 0.56f);
            nvgLineTo(vg, -r * 0.22f, 0.0f);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Feather: {
            nvgMoveTo(vg, -r * 0.68f, r * 0.72f);
            nvgLineTo(vg, r * 0.68f, -r * 0.68f);
            nvgMoveTo(vg, -r * 0.42f, r * 0.42f);
            nvgBezierTo(vg, -r * 0.78f, -r * 0.25f, r * 0.05f, -r * 0.92f, r * 0.72f, -r * 0.72f);
            nvgBezierTo(vg, r * 0.82f, -r * 0.02f, r * 0.25f, r * 0.68f, -r * 0.42f, r * 0.42f);
            break;
        }
        case FoliaIcon::Flame: {
            nvgMoveTo(vg, 0.0f, -r * 0.92f);
            nvgBezierTo(vg, r * 0.75f, -r * 0.18f, r * 0.78f, r * 0.75f, 0.0f, r * 0.88f);
            nvgBezierTo(vg, -r * 0.78f, r * 0.75f, -r * 0.75f, -r * 0.18f, 0.0f, -r * 0.92f);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Droplet: {
            nvgMoveTo(vg, 0.0f, -r * 0.90f);
            nvgBezierTo(vg, r * 0.72f, r * 0.08f, r * 0.68f, r * 0.85f, 0.0f, r * 0.85f);
            nvgBezierTo(vg, -r * 0.68f, r * 0.85f, -r * 0.72f, r * 0.08f, 0.0f, -r * 0.90f);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Snowflake: {
            for (int i = 0; i < 6; ++i) {
                const float a = static_cast<float>(i) * (kPi / 3.0f);
                const float ex = std::cos(a) * r * 0.92f;
                const float ey = std::sin(a) * r * 0.92f;
                nvgMoveTo(vg, 0.0f, 0.0f);
                nvgLineTo(vg, ex, ey);
                const float mx = std::cos(a) * r * 0.56f;
                const float my = std::sin(a) * r * 0.56f;
                nvgMoveTo(vg, mx, my);
                nvgLineTo(vg, mx + std::cos(a + 0.65f) * r * 0.28f, my + std::sin(a + 0.65f) * r * 0.28f);
                nvgMoveTo(vg, mx, my);
                nvgLineTo(vg, mx + std::cos(a - 0.65f) * r * 0.28f, my + std::sin(a - 0.65f) * r * 0.28f);
            }
            break;
        }
        case FoliaIcon::Flower: {
            for (int i = 0; i < 5; ++i) {
                const float a = -kPi * 0.5f + static_cast<float>(i) * (kTwoPi / 5.0f);
                nvgCircle(vg, std::cos(a) * r * 0.48f, std::sin(a) * r * 0.48f, r * 0.36f);
            }
            nvgCircle(vg, 0.0f, 0.0f, r * 0.22f);
            break;
        }
        case FoliaIcon::Prism: {
            nvgMoveTo(vg, 0.0f, -r * 0.88f);
            nvgLineTo(vg, r * 0.86f, r * 0.68f);
            nvgLineTo(vg, -r * 0.86f, r * 0.68f);
            nvgClosePath(vg);
            nvgMoveTo(vg, -r * 0.95f, r * 0.08f);
            nvgLineTo(vg, r * 0.95f, -r * 0.14f);
            break;
        }
        case FoliaIcon::Clock: {
            nvgCircle(vg, 0.0f, 0.0f, r * 0.88f);
            nvgMoveTo(vg, 0.0f, -r * 0.52f);
            nvgLineTo(vg, 0.0f, 0.0f);
            nvgLineTo(vg, r * 0.38f, r * 0.22f);
            break;
        }
        case FoliaIcon::Eye: {
            nvgMoveTo(vg, -r * 0.92f, 0.0f);
            nvgQuadTo(vg, 0.0f, -r * 0.72f, r * 0.92f, 0.0f);
            nvgQuadTo(vg, 0.0f, r * 0.72f, -r * 0.92f, 0.0f);
            nvgClosePath(vg);
            nvgCircle(vg, 0.0f, 0.0f, r * 0.26f);
            break;
        }
        case FoliaIcon::Crown: {
            nvgMoveTo(vg, -r * 0.82f, r * 0.58f);
            nvgLineTo(vg, -r * 0.88f, -r * 0.42f);
            nvgLineTo(vg, -r * 0.34f, r * 0.04f);
            nvgLineTo(vg, 0.0f, -r * 0.62f);
            nvgLineTo(vg, r * 0.34f, r * 0.04f);
            nvgLineTo(vg, r * 0.88f, -r * 0.42f);
            nvgLineTo(vg, r * 0.82f, r * 0.58f);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Bolt: {
            nvgMoveTo(vg, r * 0.14f, -r * 0.92f);
            nvgLineTo(vg, -r * 0.58f, r * 0.08f);
            nvgLineTo(vg, 0.02f * r, r * 0.08f);
            nvgLineTo(vg, -r * 0.14f, r * 0.92f);
            nvgLineTo(vg, r * 0.58f, -r * 0.08f);
            nvgLineTo(vg, -0.02f * r, -r * 0.08f);
            nvgClosePath(vg);
            break;
        }
        case FoliaIcon::Waves: {
            for (int row = -1; row <= 1; ++row) {
                const float y = static_cast<float>(row) * r * 0.42f;
                nvgMoveTo(vg, -r * 0.88f, y);
                nvgQuadTo(vg, -r * 0.44f, y - r * 0.24f, 0.0f, y);
                nvgQuadTo(vg, r * 0.44f, y + r * 0.24f, r * 0.88f, y);
            }
            break;
        }
        case FoliaIcon::Orbit:
        case FoliaIcon::Count:
        default: {
            nvgCircle(vg, 0.0f, 0.0f, r * 0.22f);
            nvgEllipse(vg, 0.0f, 0.0f, r * 0.92f, r * 0.36f);
            nvgCircle(vg, r * 0.65f, -r * 0.25f, r * 0.14f);
            break;
        }
    }
}

} // namespace

FoliaIcon pickFoliaIcon(std::uint32_t seed, int salt) {
    std::uint32_t x = seed ^ (static_cast<std::uint32_t>(salt) * 2654435761u);
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    return static_cast<FoliaIcon>(x % static_cast<std::uint32_t>(FoliaIcon::Count));
}

void drawFoliaIcon(
    NVGcontext* vg,
    FoliaIcon icon,
    float cx,
    float cy,
    float radius,
    NVGcolor strokeColor,
    float strokeWidth,
    float rotationRad) {
    if (!vg || radius <= 0.5f || strokeColor.a <= 0.004f) return;
    nvgSave(vg);
    nvgTranslate(vg, cx, cy);
    if (std::abs(rotationRad) > 1e-4f) nvgRotate(vg, rotationRad);
    nvgLineCap(vg, NVG_ROUND);
    nvgLineJoin(vg, NVG_ROUND);
    nvgBeginPath(vg);
    traceIconPath(vg, icon, radius);
    nvgStrokeColor(vg, strokeColor);
    nvgStrokeWidth(vg, strokeWidth);
    nvgStroke(vg);
    nvgRestore(vg);
}

void drawFoliaIconSticker(
    NVGcontext* vg,
    FoliaIcon icon,
    float cx,
    float cy,
    float radius,
    float rotationRad,
    NVGcolor accentColor,
    float alpha) {
    if (!vg || radius <= 1.0f || alpha <= 0.01f) return;
    nvgSave(vg);
    nvgTranslate(vg, cx, cy);
    if (std::abs(rotationRad) > 1e-4f) nvgRotate(vg, rotationRad);
    nvgLineCap(vg, NVG_ROUND);
    nvgLineJoin(vg, NVG_ROUND);

    const float outerW = std::max(4.0f, radius * 0.34f);
    const float innerW = std::max(1.8f, radius * 0.14f);

    // 1) Offset dark plum shadow
    nvgSave(vg);
    nvgTranslate(vg, radius * 0.09f, radius * 0.13f);
    nvgBeginPath(vg);
    traceIconPath(vg, icon, radius);
    nvgStrokeColor(vg, nvgRGBA(30, 16, 48, static_cast<int>(76.0f * alpha)));
    nvgStrokeWidth(vg, outerW);
    nvgStroke(vg);
    nvgRestore(vg);

    // 2) Thick crisp white die-cut outline
    nvgBeginPath(vg);
    traceIconPath(vg, icon, radius);
    nvgStrokeColor(vg, nvgRGBA(255, 255, 255, static_cast<int>(248.0f * alpha)));
    nvgStrokeWidth(vg, outerW);
    nvgStroke(vg);

    // 3) Vivid inner icon stroke
    nvgBeginPath(vg);
    traceIconPath(vg, icon, radius);
    nvgStrokeColor(vg, nvgRGBAf(accentColor.r, accentColor.g, accentColor.b, std::clamp(accentColor.a * alpha, 0.0f, 1.0f)));
    nvgStrokeWidth(vg, innerW);
    nvgStroke(vg);

    nvgRestore(vg);
}

} // namespace folia::app
