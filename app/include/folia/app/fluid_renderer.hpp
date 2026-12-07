#pragma once

#include "folia/types.hpp"

#include <nanovg.h>

namespace folia::app {

// 60fps OpenGL FBO fluid mesh gradient renderer wrapped as a NanoVG image for zero-conflict Borealis compositing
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
        std::uint64_t coverRev = 0);

    void destroy(NVGcontext* vg);

private:
    bool ensureGlInitialized(NVGcontext* vg);
    void uploadCoverIfChanged(const std::uint8_t* coverRgba64, std::uint64_t coverRev);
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
    unsigned int vao_ = 0;
    unsigned int vbo_ = 0;
    unsigned int fbo_ = 0;
    unsigned int colorTex_ = 0;
    unsigned int coverTex_ = 0;
    std::uint64_t uploadedCoverRev_ = 0;
    bool hasCoverTex_ = false;
    int nvgImageHandle_ = 0;
    int texW_ = 640;
    int texH_ = 360;
};

} // namespace folia::app
