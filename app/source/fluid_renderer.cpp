#include "folia/app/fluid_renderer.hpp"

#include <glad/glad.h>
#define NANOVG_GL3 1
#include <borealis/extern/nanovg/nanovg_gl.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

namespace folia::app {
namespace {

constexpr const char* kFallbackVert = R"GLSL(
#version 330 core
layout (location = 0) in vec2 aPos;
out vec2 vUv;
void main() {
    vUv = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

constexpr const char* kFallbackFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;
uniform float uTime;
uniform vec2 uResolution;
uniform vec3 uColor0;
uniform vec3 uColor1;
uniform vec3 uColor2;
uniform vec3 uColor3;
uniform float uBassEnergy;
uniform float uMidEnergy;
uniform float uDimFactor;
uniform float uStyleMode;
uniform float uDaylight;

void main() {
    float aspect = uResolution.x / max(uResolution.y, 1.0);
    vec2 p = (vUv - 0.5) * vec2(aspect, 1.0);
    float dist = length(p);
    float t = uTime * 0.24;
    float pulse = 1.0 + uBassEnergy * 0.22;
    vec2 c1 = vec2(-0.32 + 0.28 * sin(t * 0.71 + 0.2),  0.18 + 0.22 * cos(t * 0.53 + 1.1));
    vec2 c2 = vec2( 0.34 + 0.26 * sin(t * 0.59 + 2.4), -0.14 + 0.24 * cos(t * 0.83 + 0.5));
    vec2 c3 = vec2( 0.04 + 0.34 * sin(t * 0.47 + 4.1),  0.28 + 0.18 * cos(t * 0.67 + 2.7));
    vec2 wp = p + vec2(sin(p.y * 2.6 + t) * 0.08, cos(p.x * 2.4 - t) * 0.08) * (1.0 + uMidEnergy * 0.3);
    vec2 d1 = wp - c1;
    vec2 d2 = wp - c2;
    vec2 d3 = wp - c3;
    float w1 = exp(-dot(d1, d1) * (2.2 / pulse));
    float w2 = exp(-dot(d2, d2) * (2.5 / pulse));
    float w3 = exp(-dot(d3, d3) * 2.9);

    float isSora   = step(2.5, uStyleMode);
    float isMonet  = step(1.5, uStyleMode) * (1.0 - isSora);
    float isLatent = step(0.5, uStyleMode) * (1.0 - step(1.5, uStyleMode));
    float dayMask  = clamp(uDaylight, 0.0, 1.0);
    float skyGrad  = smoothstep(-0.55, 0.55, p.y);
    float mist     = 0.5 + 0.5 * sin(wp.x * 3.1 + wp.y * 2.4 + t * 0.8);
    vec2 hp = fract((gl_FragCoord.xy + fract(uTime) * 19.0) * vec2(123.34, 456.21));
    hp += dot(hp, hp + 45.32);
    float grainRaw = fract(hp.x * hp.y) - 0.5;

    vec3 paperBase = mix(vec3(0.945, 0.955, 0.975), clamp(uColor0, vec3(0.86), vec3(0.98)), 0.45);
    vec3 pastel1 = mix(vec3(0.92, 0.94, 0.98), uColor1, 0.44);
    vec3 pastel2 = mix(vec3(0.94, 0.92, 0.98), uColor2, 0.40);
    vec3 pastel3 = mix(vec3(0.98, 0.95, 0.91), uColor3, 0.36);
    vec3 dayCol = mix(paperBase, pastel1, clamp(w1 * 0.56, 0.0, 0.56));
    dayCol = mix(dayCol, pastel2, clamp(w2 * 0.50, 0.0, 0.50));
    dayCol = mix(dayCol, pastel3, clamp(w3 * 0.40, 0.0, 0.40));
    dayCol = mix(dayCol, mix(vec3(0.86, 0.92, 0.99), vec3(0.96, 0.97, 0.99), skyGrad), 0.48 * isSora);
    dayCol = mix(dayCol, mix(pastel1, pastel3, 0.55), mist * 0.20 * isMonet);
    dayCol = mix(dayCol, vec3(0.945, 0.953, 0.972), 0.32 * isLatent);
    dayCol = dayCol * mix(0.945, 1.0, 1.0 - smoothstep(0.55, 1.35, dist)) + grainRaw * 0.012;

    vec3 nightCol = mix(uColor0 * 0.72, uColor1, clamp(w1 * 0.85, 0.0, 1.0));
    nightCol = mix(nightCol, uColor2, clamp(w2 * 0.78, 0.0, 1.0));
    nightCol += uColor3 * w3 * (0.36 + uBassEnergy * 0.24);
    vec3 deepSky = mix(uColor0 * 0.42 + vec3(0.015, 0.025, 0.06), uColor1 * 0.45 + vec3(0.02, 0.03, 0.08), skyGrad);
    float nebTerm = p.y + 0.12 - sin(p.x * 1.8 + t * 0.5) * 0.14;
    float nebula = exp(-(nebTerm * nebTerm) * 5.2);
    vec3 nightSora = mix(nightCol * 0.35, deepSky, 0.72) + uColor3 * nebula * (0.14 + uMidEnergy * 0.12);
    vec3 nightMonet = mix(nightCol, mix(uColor1, uColor3, 0.55), mist * 0.22);
    float beamTerm = (wp.x * 0.62 - wp.y * 0.78) - sin(t * 0.7) * 0.25;
    float beam = exp(-(beamTerm * beamTerm) * 6.5);
    vec3 nightLatent = mix(uColor0 * 0.55, nightCol, 0.52) + uColor3 * beam * (0.10 + uBassEnergy * 0.14);
    nightCol = mix(nightCol, nightSora, isSora);
    nightCol = mix(nightCol, nightMonet, isMonet);
    nightCol = mix(nightCol, nightLatent, isLatent);
    nightCol = nightCol * mix(0.60, 1.0, 1.0 - smoothstep(0.45, 1.25, dist)) + grainRaw * 0.022;
    nightCol *= uDimFactor;
    nightCol = nightCol / (1.0 + nightCol * 0.32);

    vec3 finalCol = mix(nightCol, dayCol, dayMask);
    FragColor = vec4(clamp(finalCol, vec3(0.0), vec3(1.0)), 1.0);
}
)GLSL";

std::string loadShaderText(const char* path, const char* fallback) {
    std::ifstream ifs(path);
    if (!ifs) return fallback;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    std::string s = oss.str();
    return s.empty() ? std::string(fallback) : s;
}

GLuint compileShader(GLenum type, const std::string& src) {
    GLuint s = glCreateShader(type);
    const char* ptr = src.c_str();
    glShaderSource(s, 1, &ptr, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

} // namespace

FluidBackgroundRenderer::~FluidBackgroundRenderer() {
    destroy(nullptr);
}

void FluidBackgroundRenderer::destroy(NVGcontext* vg) {
    if (nvgImageHandle_ > 0 && vg) {
        nvgDeleteImage(vg, nvgImageHandle_);
    }
    nvgImageHandle_ = 0;
    if (fbo_) { glDeleteFramebuffers(1, &fbo_); fbo_ = 0; }
    if (colorTex_) { glDeleteTextures(1, &colorTex_); colorTex_ = 0; }
    if (coverTex_) { glDeleteTextures(1, &coverTex_); coverTex_ = 0; }
    uploadedCoverRev_ = 0;
    hasCoverTex_ = false;
    if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    if (program_) { glDeleteProgram(program_); program_ = 0; }
    glReady_ = false;
}

bool FluidBackgroundRenderer::ensureGlInitialized(NVGcontext* vg) {
    if (attemptedInit_) return glReady_;
    attemptedInit_ = true;

    std::string vsSrc = loadShaderText("romfs:/shaders/fluid_bg.vert", kFallbackVert);
    std::string fsSrc = loadShaderText("romfs:/shaders/fluid_bg.frag", kFallbackFrag);

    GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    program_ = glCreateProgram();
    glAttachShader(program_, vs);
    glAttachShader(program_, fs);
    glLinkProgram(program_);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(program_, GL_LINK_STATUS, &linked);
    if (!linked) {
        glDeleteProgram(program_);
        program_ = 0;
        return false;
    }

    // Save current GL state before creating FBO & quad VAO
    GLint prevVao = 0, prevFbo = 0, prevTex = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);

    static constexpr float kQuad[12] = {
        -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,
        -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,
    };

    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuad), kQuad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    glGenTextures(1, &colorTex_);
    glBindTexture(GL_TEXTURE_2D, colorTex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, texW_, texH_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // 64x64 soft album cover texture bound on GL_TEXTURE1 for real Fluid/Monet/Nomand cover shaders
    static const std::uint8_t kFallbackPix[4] = {24, 30, 48, 255};
    glGenTextures(1, &coverTex_);
    glBindTexture(GL_TEXTURE_2D, coverTex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, kFallbackPix);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex_, 0);

    bool complete = (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
    glBindVertexArray(static_cast<GLuint>(prevVao));

    if (!complete) {
        destroy(vg);
        return false;
    }

    nvgImageHandle_ = nvglCreateImageFromHandleGL3(vg, colorTex_, texW_, texH_, NVG_IMAGE_FLIPY | NVG_IMAGE_NODELETE);
    glReady_ = (nvgImageHandle_ > 0);
    return glReady_;
}

void FluidBackgroundRenderer::uploadCoverIfChanged(const std::uint8_t* coverRgba64, std::uint64_t coverRev) {
    if (!coverTex_) return;
    if (!coverRgba64 || coverRev == 0) {
        hasCoverTex_ = false;
        return;
    }
    if (coverRev == uploadedCoverRev_ && hasCoverTex_) return;
    GLint prevTex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glBindTexture(GL_TEXTURE_2D, coverTex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, coverRgba64);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
    uploadedCoverRev_ = coverRev;
    hasCoverTex_ = true;
}

void FluidBackgroundRenderer::render(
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
    const std::uint8_t* coverRgba64,
    std::uint64_t coverRev) {
    if (!vg || width <= 0.0f || height <= 0.0f) return;

    if (!ensureGlInitialized(vg)) {
        renderNanoVgFallback(vg, x, y, width, height, timeSec, palette, bands, dimFactor);
        return;
    }

    uploadCoverIfChanged(coverRgba64, coverRev);

    // Theme-matched opaque backdrop color used both to clear the offscreen FBO and as an
    // opaque NanoVG base layer (prevents Borealis system clear color #EBEBEB from bleeding
    // through on async-shader first frames or unsupported host pipelines).
    const float bgR = palette.isDaylight
        ? std::clamp(0.945f * 0.55f + std::clamp(palette.backdrop.r, 0.86f, 0.98f) * 0.45f, 0.0f, 1.0f)
        : std::clamp(palette.backdrop.r * 0.72f * dimFactor, 0.0f, 1.0f);
    const float bgG = palette.isDaylight
        ? std::clamp(0.955f * 0.55f + std::clamp(palette.backdrop.g, 0.86f, 0.98f) * 0.45f, 0.0f, 1.0f)
        : std::clamp(palette.backdrop.g * 0.72f * dimFactor, 0.0f, 1.0f);
    const float bgB = palette.isDaylight
        ? std::clamp(0.975f * 0.55f + std::clamp(palette.backdrop.b, 0.86f, 0.98f) * 0.45f, 0.0f, 1.0f)
        : std::clamp(palette.backdrop.b * 0.72f * dimFactor, 0.0f, 1.0f);

    // Preserve Borealis / NanoVG GL state strictly around offscreen FBO pass
    GLint prevProgram = 0, prevFbo = 0, prevVao = 0, prevArrayBuf = 0, prevTex2d = 0, prevActiveTex = GL_TEXTURE0;
    GLint prevViewport[4]{};
    GLfloat prevClearColor[4]{};
    GLboolean prevBlend = glIsEnabled(GL_BLEND);
    GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean prevDepth = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prevCull = glIsEnabled(GL_CULL_FACE);
    GLboolean prevStencil = glIsEnabled(GL_STENCIL_TEST);

    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex2d);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClearColor);

    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, texW_, texH_);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    glClearColor(bgR, bgG, bgB, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(program_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, coverTex_);
    glUniform1i(glGetUniformLocation(program_, "uCoverTex"), 1);
    glUniform1f(glGetUniformLocation(program_, "uHasCover"), hasCoverTex_ ? 1.0f : 0.0f);
    glUniform1f(glGetUniformLocation(program_, "uTime"), timeSec);
    glUniform2f(glGetUniformLocation(program_, "uResolution"), static_cast<float>(texW_), static_cast<float>(texH_));
    glUniform3f(glGetUniformLocation(program_, "uColor0"), palette.backdrop.r, palette.backdrop.g, palette.backdrop.b);
    glUniform3f(glGetUniformLocation(program_, "uColor1"), palette.orbPrimary.r, palette.orbPrimary.g, palette.orbPrimary.b);
    glUniform3f(glGetUniformLocation(program_, "uColor2"), palette.orbSecondary.r, palette.orbSecondary.g, palette.orbSecondary.b);
    glUniform3f(glGetUniformLocation(program_, "uColor3"), palette.orbHighlight.r, palette.orbHighlight.g, palette.orbHighlight.b);
    glUniform1f(glGetUniformLocation(program_, "uBassEnergy"), bands.bass);
    glUniform1f(glGetUniformLocation(program_, "uMidEnergy"), bands.mid);
    glUniform1f(glGetUniformLocation(program_, "uBeatImpact"), bands.beatImpact);
    glUniform1f(glGetUniformLocation(program_, "uDimFactor"), dimFactor);
    float styleCode = 0.0f;
    if (style == BackgroundStyle::Latent) styleCode = 1.0f;
    else if (style == BackgroundStyle::Monet) styleCode = 2.0f;
    else if (style == BackgroundStyle::Nomand) styleCode = 3.0f;
    else if (style == BackgroundStyle::Sora) styleCode = 4.0f;
    glUniform1f(glGetUniformLocation(program_, "uStyleMode"), styleCode);
    glUniform1f(glGetUniformLocation(program_, "uDaylight"), palette.isDaylight ? 1.0f : 0.0f);

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    // Restore GL state completely before NanoVG paints the quad
    glActiveTexture(static_cast<GLenum>(prevActiveTex));
    glBindVertexArray(static_cast<GLuint>(prevVao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevArrayBuf));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex2d));
    glUseProgram(static_cast<GLuint>(prevProgram));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glClearColor(prevClearColor[0], prevClearColor[1], prevClearColor[2], prevClearColor[3]);
    if (prevBlend) glEnable(GL_BLEND);
    if (prevScissor) glEnable(GL_SCISSOR_TEST);
    if (prevDepth) glEnable(GL_DEPTH_TEST);
    if (prevCull) glEnable(GL_CULL_FACE);
    if (prevStencil) glEnable(GL_STENCIL_TEST);

    // Opaque base backdrop first, then composite the 60fps fluid FBO texture on top
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillColor(vg, nvgRGBf(bgR, bgG, bgB));
    nvgFill(vg);

    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, nvgImageHandle_, 1.0f));
    nvgFill(vg);
}

void FluidBackgroundRenderer::renderNanoVgFallback(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    float timeSec,
    const ThemePalette& palette,
    const AudioBands& bands,
    float dimFactor) {
    const float bgScale = palette.isDaylight ? 1.0f : dimFactor;
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillColor(vg, nvgRGBf(palette.backdrop.r * bgScale, palette.backdrop.g * bgScale, palette.backdrop.b * bgScale));
    nvgFill(vg);

    auto drawOrb = [&](float cx, float cy, float r, const RgbColor& c, float a) {
        NVGpaint p = nvgRadialGradient(
            vg, cx, cy, r * 0.1f, r,
            nvgRGBAf(c.r * bgScale, c.g * bgScale, c.b * bgScale, a),
            nvgRGBAf(c.r * bgScale, c.g * bgScale, c.b * bgScale, 0.0f));
        nvgBeginPath(vg);
        nvgRect(vg, x, y, width, height);
        nvgFillPaint(vg, p);
        nvgFill(vg);
    };

    float pulse = 1.0f + bands.bass * 0.2f;
    const float a1 = palette.isDaylight ? 0.34f : 0.65f;
    const float a2 = palette.isDaylight ? 0.28f : 0.55f;
    drawOrb(x + width * (0.28f + 0.14f * std::sin(timeSec * 0.25f)),
            y + height * (0.32f + 0.12f * std::cos(timeSec * 0.21f)),
            width * 0.55f * pulse, palette.orbPrimary, a1);
    drawOrb(x + width * (0.72f + 0.14f * std::cos(timeSec * 0.19f)),
            y + height * (0.68f + 0.12f * std::sin(timeSec * 0.27f)),
            width * 0.50f * pulse, palette.orbSecondary, a2);
}

} // namespace folia::app
