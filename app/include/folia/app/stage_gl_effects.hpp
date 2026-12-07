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

// Switch Tegra X1 / OpenGL 3.3 Core multi-pass stage optical engine:
// 1) Volumetric Tyndall Light Field (Lumiere lightFieldShader.ts)
// 2) 4-level Dual-Kawase HDR Bloom + radial chromatic dispersion (bloomFilter.ts)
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

    bool attemptedInit_ = false;
    bool glReady_ = false;

    std::uint32_t vao_ = 0;
    std::uint32_t vbo_ = 0;

    // Programs
    std::uint32_t lightProg_ = 0;
    std::uint32_t emitProg_ = 0;
    std::uint32_t downProg_ = 0;
    std::uint32_t upProg_ = 0;

    // Lumiere light field FBO (480x270)
    int lightW_ = 480;
    int lightH_ = 270;
    std::uint32_t lightFbo_ = 0;
    std::uint32_t lightTex_ = 0;
    int lightNvgImg_ = 0;

    // Dual-Kawase 4-level downsample pyramid (320x180 -> 160x90 -> 80x45 -> 40x22)
    static constexpr int kBloomLevels = 4;
    std::array<int, kBloomLevels> bloomW_{320, 160, 80, 40};
    std::array<int, kBloomLevels> bloomH_{180, 90, 45, 22};
    std::array<std::uint32_t, kBloomLevels> downFbo_{};
    std::array<std::uint32_t, kBloomLevels> downTex_{};

    // Dedicated upsample chain (levels 2 -> 1 -> 0) avoiding read/write texture feedback loops
    std::array<std::uint32_t, kBloomLevels - 1> upFbo_{};
    std::array<std::uint32_t, kBloomLevels - 1> upTex_{};
    int bloomNvgImg_ = 0;
};

} // namespace folia::app
