#pragma once

#include <array>
#include <cstdint>

#include <nanovg.h>

namespace folia::app {

// Up to 6 simultaneous volumetric spotlights ported 1:1 from
// chthollyphile/folia-major lumiere/light/lightFieldShader.ts
struct LumiereLightBeam {
    float ox = 0.5f;         // Normalized origin X [0..1] (may be off-screen)
    float oy = -0.05f;       // Normalized origin Y [0..1]
    float dx = 0.0f;         // Unit direction X
    float dy = 1.0f;         // Unit direction Y
    float spread = 0.24f;    // Half-cone tangent spread
    float softness = 0.36f;  // Cone edge feathering [0.05..1.0]
    float range = 1.35f;     // Axial attenuation length
    float intensity = 0.85f; // Radiance multiplier
    float r = 1.0f;
    float g = 0.94f;
    float b = 0.82f;
    float streaks = 0.35f;    // Fine Tyndall beam striations [0..1]
    float goboType = 0.0f;    // 0: clean, 1: venetian blinds, 2: arch/colonnade, 3: lattice
    float goboFreq = 12.0f;   // Spatial frequency of gobo shadow mask
    float dispersion = 0.0f;  // Prismatic RGB chromatic split [0..1]
};

struct LumiereLightFieldParams {
    static constexpr int kMaxBeams = 6;
    std::array<LumiereLightBeam, kMaxBeams> beams{};
    int beamCount = 0;

    float timeSec = 0.0f;
    float fogDensity = 0.42f;
    float bassEnergy = 0.0f;
    float trebleEnergy = 0.0f;
    float beatImpact = 0.0f;

    float glareX = 0.5f;
    float glareY = 0.06f;
    float glareStrength = 0.42f;
    float anamorphicStrength = 0.32f;

    float causticStrength = 0.0f;
    float waveStrength = 0.0f;
    float waveX = 0.5f;
    float waveY = 0.5f;

    // Lyric readability shield: gently attenuates harsh flare right behind active lyrics
    float shieldX = 0.5f;
    float shieldY = 0.52f;
    float shieldHalfW = 0.28f;
    float shieldHalfH = 0.14f;
    float shieldStrength = 0.40f;

    float opacity = 0.92f;
    bool isDaylight = false;
};

// Soft HDR bloom emitter fed into the 4-level Dual-Kawase bloom pyramid
// (ported from chthollyphile/folia-major bloomFilter.ts).
struct StageBloomEmitter {
    float x = 0.5f;         // Normalized screen X [0..1]
    float y = 0.5f;         // Normalized screen Y [0..1]
    float rx = 0.12f;       // Normalized half-width
    float ry = 0.05f;       // Normalized half-height
    float r = 1.0f;
    float g = 0.96f;
    float b = 0.90f;
    float intensity = 0.8f;
    float ringMode = 0.0f;  // 0: Gaussian core, 1: luminous ring/shockwave, 2: 4-point star flare
    float softness = 0.5f;
};

// Ink-field primitive for upstream chthollyphile/folia-major Metaphor (隐喻) 2-pass GLSL shader:
// Pass 1 accumulates R=primary ink, G=halftone cloud, B=accent ink; Pass 2 develops with
// 8fps flow-field warp, sandpaper rough threshold, rotated circular halftone dots, crop marks & grain.
struct MetaphorInkShape {
    float x = 0.5f;      // Normalized screen X [0..1]
    float y = 0.5f;      // Normalized screen Y [0..1]
    float sx = 0.12f;    // Normalized half-width / radius
    float sy = 0.12f;    // Normalized half-height / thickness
    float rot = 0.0f;    // Radians
    float kind = 0.0f;   // 0: metaball, 1: ring, 2: bar/rule, 3: wave
    float inkR = 1.0f;   // Primary ink weight
    float toneG = 0.4f;  // Halftone fringe weight
    float accentB = 0.0f;// Accent-colored ink weight
    float param = 0.0f;  // Dash count (bar) or half-wave count (wave)
};

struct MetaphorFieldParams {
    static constexpr int kMaxShapes = 24;
    std::array<MetaphorInkShape, kMaxShapes> shapes{};
    int shapeCount = 0;

    float timeSec = 0.0f;
    float flow = 0.72f;       // 8fps cel-animation flow-field warp strength
    float grain = 0.85f;      // Sandpaper rough edge + fine grain strength
    float dotSize = 5.5f;     // Halftone screen cell size (logical px)
    float dotAngle = 0.52f;   // Halftone screen rotation (radians, ~30 deg)
    float flood = 0.0f;       // Ink flood surge on dramatic cuts
    float invert = 0.0f;      // Paper <-> Ink inversion [0..1]
    float seed = 0.37f;       // Per-song deterministic seed [0..1]
    float seeThrough = 0.0f;  // 0: full opaque art paper, 1: translucent over backdrop

    float paperR = 0.94f, paperG = 0.92f, paperB = 0.88f;
    float inkR = 0.09f,   inkG = 0.09f,   inkB = 0.11f;
    float accentR = 0.86f, accentG = 0.28f, accentB = 0.22f;
    float toneR = 0.48f,  toneG = 0.48f,  toneB = 0.52f;
    float opacity = 1.0f;
};

// Parameters for upstream Tempera per-pixel luminance contrast inversion + 4-stop hue ramp
// (ported 1:1 from chthollyphile/folia-major tempera/temperaDifferenceFilter.ts)
struct TemperaDifferenceParams {
    float inkR = 0.96f, inkG = 0.96f, inkB = 0.98f;
    float paperR = 0.06f, paperG = 0.07f, paperB = 0.10f;
    float threshold = 0.5f;   // 0..1; >0.5 biases toward ink
    float tintAmount = 0.0f;  // 0: pure ink/paper inversion, 1: 4-stop hue ramp matched to luminance
    float tintA[3]{0.95f, 0.45f, 0.65f};
    float tintB[3]{0.98f, 0.78f, 0.36f};
    float tintC[3]{0.42f, 0.86f, 0.82f};
    float tintD[3]{0.68f, 0.58f, 0.98f};
    float opacity = 1.0f;
};

// Dedicated GPU shader parameters for Phase 3 Nebbia (雾笺) foggy rain-window / aquarium glass
struct NebbiaGlassParams {
    float timeSec = 0.0f;
    float spotX = 0.5f;         // Active singing/writing cursor X [0..1]
    float spotY = 0.48f;        // Active singing/writing cursor Y [0..1]
    float wipeProgress = 0.5f;  // [0..1] wiped fog band progress across lyric line
    float breathFog = 0.0f;     // [0..1] warm breath cloud bloom during line transition
    float rainStrength = 0.75f; // [0..1] condensation raindrops & vertical streaks
    float beatImpact = 0.0f;
    float vocalEnergy = 0.0f;
    float aquariumMode = 0.0f;  // 0: rainy-night street bokeh, 1: dream-sea jellyfish glow
    float accentR = 0.45f, accentG = 0.78f, accentB = 0.98f;
    float secR = 0.96f, secG = 0.52f, secB = 0.68f;
    float bgR = 0.04f, bgG = 0.06f, bgB = 0.11f;
    float opacity = 1.0f;
    bool isDaylight = false;
};

// Dedicated GPU shader parameters for Phase 3 Diorama (镜台) 3D perspective water-mirror & beat ripples
struct DioramaWaterParams {
    static constexpr int kMaxRipples = 6;
    float timeSec = 0.0f;
    float horizonY = 0.56f;     // Normalized screen Y of water horizon [0..1]
    float bassEnergy = 0.0f;
    float beatImpact = 0.0f;
    std::array<float, kMaxRipples> rippleX{};
    std::array<float, kMaxRipples> rippleZ{}; // [0.15..1.0] perspective depth along water plane
    std::array<float, kMaxRipples> rippleAge{}; // <0 inactive, 0..2.2s expanding
    std::array<float, kMaxRipples> rippleStrength{};
    float accentR = 0.55f, accentG = 0.78f, accentB = 1.0f;
    float secR = 0.85f, secG = 0.55f, secB = 0.95f;
    float bgR = 0.04f, bgG = 0.06f, bgB = 0.12f;
    float opacity = 1.0f;
    bool isDaylight = false;
};

// Switch Tegra X1 / OpenGL 3.3 Core multi-pass stage optical engine (Phase 0 complete):
// 1) Volumetric Tyndall Light Field (Lumiere lightFieldShader.ts)
// 2) 5-level Dual-Kawase HDR Bloom + radial chromatic dispersion (bloomFilter.ts)
// 3) 2-pass Metaphor Ink Field + Halftone/Sandpaper Develop Shader (metaphorShaders.ts)
// 4) Sonnet Radial Barrel Lens Distortion + RGB Chromatic Dispersion (sonnetLensFilter.ts)
// 5) Sonnet Monochrome-Safe Horizontal Glitch Tear Filter (sonnetGlitchFilter.ts)
// 6) Tempera 5-Tap Luminance Difference Inversion + 4-Stop Ramp (temperaDifferenceFilter.ts)
// 7) Soft-Focus 9-Tap Kawase Blur Transition Pass (styleTransition/softFocus.ts)
// All fragment shaders use strictly branchless single-exit main() for Maxwell / emulator safety.
class StageGlEffects {
public:
    static constexpr int kMaxBloomEmitters = 16;

    ~StageGlEffects();

    void destroy(NVGcontext* vg);

    void renderLumiereLightField(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        const LumiereLightFieldParams& params);

    void renderBloomPass(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        const StageBloomEmitter* emitters,
        int emitterCount,
        float opacity,
        float chromaticDispersion = 0.0022f,
        bool isDaylight = false);

    void renderMetaphorInkPass(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        const MetaphorFieldParams& params);

    // Phase 0 full GPU post-process filter passes operating on any live GL texture ID
    void renderLensDistortionPass(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        unsigned int srcTexId,
        float distortion,
        float dispersion,
        float opacity = 1.0f);

    void renderGlitchTearPass(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        unsigned int srcTexId,
        float amount,
        float seed,
        float opacity = 1.0f);

    void renderDifferenceInversionPass(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        unsigned int fgTexId,
        unsigned int bgTexId,
        const TemperaDifferenceParams& params);

    void renderSoftFocusBlurPass(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        unsigned int srcTexId,
        float blurPx,
        float scale,
        float opacity);

    void renderNebbiaGlassPass(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        const NebbiaGlassParams& params);

    void renderDioramaWaterPass(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        const DioramaWaterParams& params);

private:
    bool ensureGlInitialized(NVGcontext* vg);
    void renderLightFieldFallback(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        const LumiereLightFieldParams& params);
    void renderBloomFallback(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        const StageBloomEmitter* emitters,
        int emitterCount,
        float opacity);
    void renderMetaphorFallback(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        const MetaphorFieldParams& params);

    bool attemptedInit_ = false;
    bool glReady_ = false;

    std::uint32_t vao_ = 0;
    std::uint32_t vbo_ = 0;

    // Programs
    std::uint32_t lightProg_ = 0;
    std::uint32_t emitProg_ = 0;
    std::uint32_t downProg_ = 0;
    std::uint32_t upProg_ = 0;
    std::uint32_t metaphorFieldProg_ = 0;
    std::uint32_t metaphorDevProg_ = 0;
    std::uint32_t lensProg_ = 0;
    std::uint32_t glitchProg_ = 0;
    std::uint32_t diffProg_ = 0;
    std::uint32_t softFocusProg_ = 0;
    std::uint32_t nebbiaGlassProg_ = 0;
    std::uint32_t dioramaWaterProg_ = 0;

    // Lumiere light field FBO (480x270)
    int lightW_ = 480;
    int lightH_ = 270;
    std::uint32_t lightFbo_ = 0;
    std::uint32_t lightTex_ = 0;
    int lightNvgImg_ = 0;

    // Metaphor 2-pass ink field + developed paper FBOs (480x270)
    int metaphorW_ = 480;
    int metaphorH_ = 270;
    std::uint32_t metaphorFieldFbo_ = 0;
    std::uint32_t metaphorFieldTex_ = 0;
    std::uint32_t metaphorDevFbo_ = 0;
    std::uint32_t metaphorDevTex_ = 0;
    int metaphorNvgImg_ = 0;

    // Shared fullscreen post-processing FBO (640x360) for Lens / Glitch / Difference / SoftFocus
    int postW_ = 640;
    int postH_ = 360;
    std::uint32_t postFbo_ = 0;
    std::uint32_t postTex_ = 0;
    int postNvgImg_ = 0;

    // Dual-Kawase 5-level downsample pyramid (320x180 -> 160x90 -> 80x45 -> 40x22 -> 20x11)
    static constexpr int kBloomLevels = 5;
    std::array<int, kBloomLevels> bloomW_{320, 160, 80, 40, 20};
    std::array<int, kBloomLevels> bloomH_{180, 90, 45, 22, 11};
    std::array<std::uint32_t, kBloomLevels> downFbo_{};
    std::array<std::uint32_t, kBloomLevels> downTex_{};

    // Dedicated upsample chain (levels 3 -> 2 -> 1 -> 0) avoiding read/write texture feedback loops
    std::array<std::uint32_t, kBloomLevels - 1> upFbo_{};
    std::array<std::uint32_t, kBloomLevels - 1> upTex_{};
    int bloomNvgImg_ = 0;
};

} // namespace folia::app
