#include "folia/color_extractor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace folia {
namespace {

struct SamplePixel {
    float r, g, b;
};

struct ColorBox {
    std::vector<SamplePixel> pixels;

    float rangeR() const {
        float lo = 1.0f, hi = 0.0f;
        for (const auto& p : pixels) { lo = std::min(lo, p.r); hi = std::max(hi, p.r); }
        return hi - lo;
    }
    float rangeG() const {
        float lo = 1.0f, hi = 0.0f;
        for (const auto& p : pixels) { lo = std::min(lo, p.g); hi = std::max(hi, p.g); }
        return hi - lo;
    }
    float rangeB() const {
        float lo = 1.0f, hi = 0.0f;
        for (const auto& p : pixels) { lo = std::min(lo, p.b); hi = std::max(hi, p.b); }
        return hi - lo;
    }

    RgbColor average() const {
        if (pixels.empty()) return {0.2f, 0.2f, 0.3f};
        double sr = 0.0, sg = 0.0, sb = 0.0;
        for (const auto& p : pixels) { sr += p.r; sg += p.g; sb += p.b; }
        double inv = 1.0 / static_cast<double>(pixels.size());
        return {static_cast<float>(sr * inv), static_cast<float>(sg * inv), static_cast<float>(sb * inv)};
    }
};

float luminance(const RgbColor& c) {
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

float saturation(const RgbColor& c) {
    float mx = std::max({c.r, c.g, c.b});
    float mn = std::min({c.r, c.g, c.b});
    return mx > 1e-4f ? (mx - mn) / mx : 0.0f;
}

RgbColor boostSaturation(const RgbColor& c, float factor, float minLum, float maxLum) {
    float l = luminance(c);
    RgbColor out{
        std::clamp(l + (c.r - l) * factor, 0.0f, 1.0f),
        std::clamp(l + (c.g - l) * factor, 0.0f, 1.0f),
        std::clamp(l + (c.b - l) * factor, 0.0f, 1.0f),
    };
    float nl = luminance(out);
    if (nl > maxLum && nl > 1e-4f) {
        float s = maxLum / nl;
        out.r *= s; out.g *= s; out.b *= s;
    } else if (nl < minLum) {
        float add = minLum - nl;
        out.r = std::clamp(out.r + add, 0.0f, 1.0f);
        out.g = std::clamp(out.g + add, 0.0f, 1.0f);
        out.b = std::clamp(out.b + add, 0.0f, 1.0f);
    }
    return out;
}

RgbColor lerpRgb(const RgbColor& a, const RgbColor& b, float alpha) {
    return {
        a.r + (b.r - a.r) * alpha,
        a.g + (b.g - a.g) * alpha,
        a.b + (b.b - a.b) * alpha,
    };
}

} // namespace

ThemePalette ColorExtractor::defaultPalette(bool daylightMode) {
    ThemePalette p;
    p.isDaylight = daylightMode;
    if (daylightMode) {
        p.backdrop = {0.93f, 0.945f, 0.975f};
        p.orbPrimary = {0.62f, 0.76f, 0.97f};
        p.orbSecondary = {0.86f, 0.70f, 0.92f};
        p.orbHighlight = {0.98f, 0.87f, 0.76f};
        p.accent = {0.18f, 0.36f, 0.78f};
        p.textPrimary = {0.07f, 0.095f, 0.15f};
        p.textSecondary = {0.28f, 0.33f, 0.42f};
    }
    return p;
}

ThemePalette ColorExtractor::extractFromPixels(
    const std::uint8_t* pixels,
    int width,
    int height,
    int channels,
    bool daylightMode) {
    if (!pixels || width <= 0 || height <= 0 || channels < 3) {
        return defaultPalette(daylightMode);
    }

    // Subsample onto a ~32x32 grid for < 2 ms extraction on Switch CPU
    const int stepX = std::max(1, width / 32);
    const int stepY = std::max(1, height / 32);

    ColorBox root;
    root.pixels.reserve(1024);
    for (int y = 0; y < height; y += stepY) {
        for (int x = 0; x < width; x += stepX) {
            const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x))
                * static_cast<std::size_t>(channels);
            if (channels >= 4 && pixels[idx + 3] < 96) continue;
            root.pixels.push_back({
                static_cast<float>(pixels[idx + 0]) / 255.0f,
                static_cast<float>(pixels[idx + 1]) / 255.0f,
                static_cast<float>(pixels[idx + 2]) / 255.0f,
            });
        }
    }

    if (root.pixels.size() < 8) {
        return defaultPalette(daylightMode);
    }

    // Median-cut into 6 representative buckets
    std::vector<ColorBox> boxes;
    boxes.push_back(std::move(root));
    while (boxes.size() < 6) {
        auto it = std::max_element(boxes.begin(), boxes.end(), [](const ColorBox& a, const ColorBox& b) {
            float ra = std::max({a.rangeR(), a.rangeG(), a.rangeB()}) * std::sqrt(static_cast<float>(a.pixels.size()));
            float rb = std::max({b.rangeR(), b.rangeG(), b.rangeB()}) * std::sqrt(static_cast<float>(b.pixels.size()));
            return ra < rb;
        });
        if (it == boxes.end() || it->pixels.size() < 4) break;

        ColorBox box = std::move(*it);
        boxes.erase(it);

        float rr = box.rangeR(), rg = box.rangeG(), rb = box.rangeB();
        auto mid = box.pixels.begin() + static_cast<std::ptrdiff_t>(box.pixels.size() / 2);
        std::nth_element(box.pixels.begin(), mid, box.pixels.end(), [&](const SamplePixel& a, const SamplePixel& b) {
            if (rr >= rg && rr >= rb) return a.r < b.r;
            if (rg >= rb) return a.g < b.g;
            return a.b < b.b;
        });

        ColorBox left, right;
        left.pixels.assign(box.pixels.begin(), mid);
        right.pixels.assign(mid, box.pixels.end());
        boxes.push_back(std::move(left));
        boxes.push_back(std::move(right));
    }

    std::vector<RgbColor> swatches;
    swatches.reserve(boxes.size());
    for (const auto& b : boxes) swatches.push_back(b.average());

    // Rank by vibrancy (saturation * mid-luminance weight)
    std::sort(swatches.begin(), swatches.end(), [](const RgbColor& a, const RgbColor& b) {
        float sa = saturation(a) * (1.0f - std::abs(luminance(a) - 0.5f));
        float sb = saturation(b) * (1.0f - std::abs(luminance(b) - 0.5f));
        return sa > sb;
    });

    const RgbColor c0 = swatches[0];
    const RgbColor c1 = swatches.size() > 1 ? swatches[1] : c0;
    const RgbColor c2 = swatches.size() > 2 ? swatches[2] : c1;
    const RgbColor deepest = *std::min_element(swatches.begin(), swatches.end(), [](const RgbColor& a, const RgbColor& b) {
        return luminance(a) < luminance(b);
    });

    ThemePalette p = defaultPalette(daylightMode);
    if (!daylightMode) {
        p.backdrop = boostSaturation(deepest, 1.15f, 0.04f, 0.14f);
        p.orbPrimary = boostSaturation(c0, 1.35f, 0.18f, 0.52f);
        p.orbSecondary = boostSaturation(c1, 1.30f, 0.16f, 0.48f);
        p.orbHighlight = boostSaturation(c2, 1.25f, 0.45f, 0.80f);
        p.accent = boostSaturation(c0, 1.30f, 0.58f, 0.86f);
    } else {
        p.backdrop = boostSaturation(c2, 0.45f, 0.86f, 0.94f);
        p.orbPrimary = boostSaturation(c0, 1.10f, 0.56f, 0.78f);
        p.orbSecondary = boostSaturation(c1, 1.05f, 0.60f, 0.82f);
        p.orbHighlight = boostSaturation(c2, 0.90f, 0.72f, 0.90f);
        p.accent = boostSaturation(c0, 1.25f, 0.25f, 0.48f);
    }
    return p;
}

ThemePalette ColorExtractor::blendPalette(const ThemePalette& current, const ThemePalette& target, float dt, float speed) {
    float alpha = 1.0f - std::exp(-std::max(0.0f, dt) * speed);
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    ThemePalette out = target;
    out.backdrop = lerpRgb(current.backdrop, target.backdrop, alpha);
    out.orbPrimary = lerpRgb(current.orbPrimary, target.orbPrimary, alpha);
    out.orbSecondary = lerpRgb(current.orbSecondary, target.orbSecondary, alpha);
    out.orbHighlight = lerpRgb(current.orbHighlight, target.orbHighlight, alpha);
    out.accent = lerpRgb(current.accent, target.accent, alpha);
    out.textPrimary = lerpRgb(current.textPrimary, target.textPrimary, alpha);
    out.textSecondary = lerpRgb(current.textSecondary, target.textSecondary, alpha);
    return out;
}

} // namespace folia
