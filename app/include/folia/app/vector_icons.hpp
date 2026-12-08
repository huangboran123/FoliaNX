#pragma once

#include <cstdint>
#include <nanovg.h>

namespace folia::app {

// Shared Switch-native lightweight NanoVG vector icon kit replacing desktop Lucide SVG paths
// for Lumiere, Hanabi, Monet, Sonnet, and Tempera visualizers (zero external assets, crisp at any scale).
enum class FoliaIcon : std::uint8_t {
    Star = 0,
    Sparkles = 1,
    Moon = 2,
    Sun = 3,
    Cloud = 4,
    Heart = 5,
    Music = 6,
    Compass = 7,
    Feather = 8,
    Flame = 9,
    Droplet = 10,
    Snowflake = 11,
    Flower = 12,
    Prism = 13,
    Clock = 14,
    Eye = 15,
    Crown = 16,
    Bolt = 17,
    Waves = 18,
    Orbit = 19,
    Count = 20,
};

// Deterministic icon picker seeded by song/cue hash
FoliaIcon pickFoliaIcon(std::uint32_t seed, int salt = 0);

// Crisp stroke-based Lucide-style vector icon centered at (cx, cy) with radius r
void drawFoliaIcon(
    NVGcontext* vg,
    FoliaIcon icon,
    float cx,
    float cy,
    float radius,
    NVGcolor strokeColor,
    float strokeWidth = 1.6f,
    float rotationRad = 0.0f);

// Die-cut white-bordered sticker icon (matching upstream hanabi/collagePainters.ts icon())
void drawFoliaIconSticker(
    NVGcontext* vg,
    FoliaIcon icon,
    float cx,
    float cy,
    float radius,
    float rotationRad,
    NVGcolor accentColor,
    float alpha = 1.0f);

} // namespace folia::app
