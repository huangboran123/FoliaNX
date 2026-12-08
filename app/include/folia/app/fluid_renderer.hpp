#pragma once

#include "folia/types.hpp"

#include <cstdint>
#include <nanovg.h>

namespace folia::app {

// 60fps OpenGL 3.3 FBO 6-engine background renderer wrapped as a NanoVG image for zero-conflict Borealis compositing:
// - Common (cover-sampled fluid), Latent (MeshGradient + 4x4 Bayer), Monet (oil wash + vertical brush),
//   Nomand (5 selectable Paper Shaders), Sora (deep nebula + 150 independent GPU star sprites),
//   Custom (local SD / URL wallpaper with object-fit: cover + readability gradient)
// - Built-in zero-copy ping-pong FBO softFocus crossfade when switching background styles or Nomand filters
class FluidBackgroundRenderer {
public:
    FluidBackgroundRenderer() = default;
    ~FluidBackgroundRenderer();

    FluidBackgroundRenderer(const FluidBackgroundRenderer&) = delete;
    FluidBackgroundRenderer& operator=(const FluidBackgroundRenderer&) = delete;

    void render(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        float timeSec,
        const ThemePalette& palette,
        const AudioBands& bands,
        BackgroundStyle style,
        float dimFactor,
        const std::uint8_t* coverRgba64 = nullptr,
        std::uint64_t coverRev = 0,
        NomandEffect nomandEffect = NomandEffect::FlutedGlass,
        const std::uint8_t* customRgba = nullptr,
        int customW = 0,
        int customH = 0,
        std::uint64_t customRev = 0,
        float dtSec = 0.0166f);

    // Live FBO OpenGL texture handle (for downstream GPU softFocus / lens / difference passes)
    unsigned int colorTextureId() const { return colorTex_; }
    int textureWidth() const { return texW_; }
    int textureHeight() const { return texH_; }

    void destroy(NVGcontext* vg);

private:
    bool ensureGlInitialized(NVGcontext* vg);
    void uploadCoverIfChanged(const std::uint8_t* coverRgba64, std::uint64_t coverRev);
    void uploadCustomIfChanged(const std::uint8_t* customRgba, int customW, int customH, std::uint64_t customRev);
    void renderNanoVgFallback(
        NVGcontext* vg,
        float x,
        float y,
        float width,
        float height,
        float timeSec,
        const ThemePalette& palette,
        const AudioBands& bands,
        float dimFactor);

    bool attemptedInit_ = false;
    bool glReady_ = false;
    unsigned int program_ = 0;
    unsigned int soraStarProg_ = 0;
    unsigned int vao_ = 0;
    unsigned int vbo_ = 0;
    unsigned int soraVao_ = 0;
    unsigned int soraVbo_ = 0;
    unsigned int fbo_ = 0;
    unsigned int colorTex_ = 0;
    unsigned int prevFbo_ = 0;
    unsigned int prevColorTex_ = 0;
    unsigned int coverTex_ = 0;
    unsigned int customTex_ = 0;

    std::uint64_t uploadedCoverRev_ = 0;
    bool hasCoverTex_ = false;
    std::uint64_t uploadedCustomRev_ = 0;
    bool hasCustomTex_ = false;
    float customAspect_ = 16.0f / 9.0f;

    int nvgImageHandle_ = 0;
    int prevNvgImageHandle_ = 0;
    int texW_ = 640;
    int texH_ = 360;

    // Ping-pong softFocus background transition state
    BackgroundStyle lastStyle_ = BackgroundStyle::Fluid;
    NomandEffect lastNomand_ = NomandEffect::FlutedGlass;
    bool styleInit_ = false;
    float bgTrans_ = 1.0f;
};

} // namespace folia::app
