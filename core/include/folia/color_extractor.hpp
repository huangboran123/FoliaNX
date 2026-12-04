#pragma once

#include "folia/types.hpp"

#include <cstdint>

namespace folia {

class ColorExtractor {
public:
    // Extracts a harmonious Folia ThemePalette from raw RGB or RGBA album cover pixels
    static ThemePalette extractFromPixels(
        const std::uint8_t* pixels,
        int width,
        int height,
        int channels,
        bool daylightMode = false);

    static ThemePalette defaultPalette(bool daylightMode = false);

    // Smoothly interpolates between palettes on song switches (dt in seconds)
    static ThemePalette blendPalette(const ThemePalette& current, const ThemePalette& target, float dt, float speed = 2.8f);
};

} // namespace folia
