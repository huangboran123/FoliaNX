#include "folia/app/stage_gl_effects.hpp"

#include <glad/glad.h>
#define NANOVG_GL3 1
#include <borealis/extern/nanovg/nanovg_gl.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace folia::app {
namespace {

constexpr const char* kQuadVert = R"GLSL(
#version 330 core
layout (location = 0) in vec2 aPos;
out vec2 vUv;
void main() {
    vUv = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

// 1:1 Maxwell-safe branchless single-exit GLSL 330 port of
// chthollyphile/folia-major lumiere/light/lightFieldShader.ts:
// Up to 6 volumetric spotlight cones x 3-octave FBM Tyndall fog x gobo blinds/arches/lattice
// x prismatic chromatic dispersion x glare/anamorphic streak x aquatic caustics x wave rings
// x lyric readability shield.
constexpr const char* kLumiereFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uTime;
uniform float uAspect;
uniform float uFogDensity;
uniform float uBass;
uniform float uTreble;
uniform float uBeat;
uniform float uBeamCount;
uniform float uShieldStrength;
uniform vec4 uGlare;       // xy=pos, z=strength, w=anamorphic
uniform vec4 uWaveCaustic; // xy=waveOrigin, z=waveStrength, w=causticStrength
uniform vec4 uShield;      // xy=center, zw=halfExtents

uniform vec4 uBeamPosDir[6];  // xy=origin, zw=dir
uniform vec4 uBeamShape[6];   // x=spread, y=softness, z=range, w=intensity
uniform vec4 uBeamColDisp[6]; // rgb=color, w=dispersion
uniform vec4 uBeamFx[6];      // x=streaks, y=goboType, z=goboFreq, w=unused

void main() {
    // Flip Y so normalized coordinates match NanoVG top-down screen space (0=top, 1=bottom)
    vec2 uv = vec2(vUv.x, 1.0 - vUv.y);
    vec2 aspectScale = vec2(uAspect, 1.0);

    // 3-octave inlined value-noise FBM for drifting volumetric Tyndall mist (no helper calls)
    float fbm = 0.0;
    float amp = 0.54;
    vec2 np = uv * vec2(3.6, 2.4) + vec2(uTime * 0.045, -uTime * 0.028);
    for (int oct = 0; oct < 3; ++oct) {
        vec2 ip = floor(np);
        vec2 fp = fract(np);
        vec2 u2 = fp * fp * (3.0 - 2.0 * fp);

        vec2 p00 = ip;
        vec2 p10 = ip + vec2(1.0, 0.0);
        vec2 p01 = ip + vec2(0.0, 1.0);
        vec2 p11 = ip + vec2(1.0, 1.0);

        float h00 = fract(sin(dot(p00, vec2(127.1, 311.7))) * 43758.5453);
        float h10 = fract(sin(dot(p10, vec2(127.1, 311.7))) * 43758.5453);
        float h01 = fract(sin(dot(p01, vec2(127.1, 311.7))) * 43758.5453);
        float h11 = fract(sin(dot(p11, vec2(127.1, 311.7))) * 43758.5453);

        float nx0 = mix(h00, h10, u2.x);
        float nx1 = mix(h01, h11, u2.x);
        fbm += mix(nx0, nx1, u2.y) * amp;

        np = vec2(np.x * 1.62 - np.y * 1.18, np.x * 1.18 + np.y * 1.62) + vec2(3.1, 1.7);
        amp *= 0.50;
    }

    float fogMod = mix(0.62, 1.48, clamp(fbm, 0.0, 1.0));
    float mistBase = mix(1.0, fogMod, clamp(uFogDensity, 0.0, 1.0));
    float beatLift = 1.0 + uBass * 0.24 + uBeat * 0.34;

    vec3 accum = vec3(0.0);

    // Evaluate all 6 volumetric spotlight beams branchlessly
    for (int i = 0; i < 6; ++i) {
        float fi = float(i);
        float activeMask = step(fi + 0.5, uBeamCount);

        vec2 origin = uBeamPosDir[i].xy;
        vec2 dirRaw = uBeamPosDir[i].zw;
        float dirLen = max(length(dirRaw), 0.0001);
        vec2 dir = dirRaw / dirLen;
        vec2 perpAxis = vec2(-dir.y, dir.x);

        vec2 rel = (uv - origin) * aspectScale;
        vec2 dirA = dir * aspectScale;
        float dirALen = max(length(dirA), 0.0001);
        dirA /= dirALen;
        vec2 perpA = vec2(-dirA.y, dirA.x);

        float along = dot(rel, dirA);
        float perp = dot(rel, perpA);

        float spread = max(uBeamShape[i].x, 0.04);
        float soft = clamp(uBeamShape[i].y, 0.06, 0.98);
        float range = max(uBeamShape[i].z, 0.25);
        float inten = uBeamShape[i].w;

        float halfW = max(0.022, along * spread + 0.018);
        float ang = perp / halfW;

        // Axial fade-in from aperture + exponential distance falloff
        float forward = smoothstep(-0.02, 0.08, along);
        float atten = exp(-max(along, 0.0) * (1.42 / range)) * (1.0 - smoothstep(range * 0.72, range * 1.38, along));

        // Chromatic angular dispersion (Prism / Optics rigs)
        float disp = uBeamColDisp[i].w * 0.22;
        float edgeIn = max(0.05, 1.0 - soft);
        float maskR = 1.0 - smoothstep(edgeIn, 1.15, abs(ang - disp));
        float maskG = 1.0 - smoothstep(edgeIn, 1.15, abs(ang));
        float maskB = 1.0 - smoothstep(edgeIn, 1.15, abs(ang + disp));
        vec3 coneMask = vec3(maskR, maskG, maskB);

        // Soft core spine luminance
        float coreGlow = exp(-(ang * ang) * 2.8) * 0.42;

        // Volumetric Tyndall ray striations
        float streakAmt = uBeamFx[i].x;
        float rayWave = 0.5 + 0.5 * sin(ang * 16.0 + fi * 1.9 + uTime * (0.28 + fi * 0.04))
                            * cos(ang * 31.0 - uTime * 0.19 + fbm * 2.4);
        float streaks = mix(1.0, 0.56 + 0.74 * rayWave, clamp(streakAmt, 0.0, 1.0));

        // Gobo shadow patterns (0: none, 1: venetian blinds, 2: arch/colonnade, 3: lattice)
        float gType = uBeamFx[i].y;
        float gFreq = max(uBeamFx[i].z, 2.0);
        float isBlinds  = step(0.5, gType) * (1.0 - step(1.5, gType));
        float isArch    = step(1.5, gType) * (1.0 - step(2.5, gType));
        float isLattice = step(2.5, gType);

        float blindsMask = smoothstep(-0.22, 0.35, sin(ang * gFreq + uTime * 0.12));
        float archFrac = abs(fract(ang * gFreq * 0.28 + 0.5) - 0.5);
        float archMask = smoothstep(0.08, 0.24, archFrac);
        float latA = smoothstep(-0.18, 0.28, sin((ang * 0.85 + along * 0.45) * gFreq * 0.7));
        float latB = smoothstep(-0.18, 0.28, sin((ang * 0.85 - along * 0.45) * gFreq * 0.7));
        float latticeMask = 0.28 + 0.72 * max(latA, latB);

        float gobo = 1.0;
        gobo = mix(gobo, 0.18 + 0.82 * blindsMask, isBlinds);
        gobo = mix(gobo, 0.14 + 0.86 * archMask, isArch);
        gobo = mix(gobo, latticeMask, isLattice);

        // Source aperture hotspot near beam origin
        float srcDist2 = dot(rel, rel);
        float aperture = exp(-srcDist2 * 36.0) * 0.36;

        vec3 bCol = uBeamColDisp[i].rgb;
        vec3 beamRgb = bCol * (coneMask + vec3(coreGlow)) * forward * atten * streaks * gobo * mistBase;
        beamRgb += bCol * aperture * (0.65 + 0.35 * uBeat);

        accum += beamRgb * inten * beatLift * activeMask;
    }

    // Glare core & horizontal anamorphic streak around primary light rig origin
    vec2 gRel = (uv - uGlare.xy) * aspectScale;
    float gRadial = exp(-dot(gRel, gRel) * 26.0) * uGlare.z * (0.85 + uBeat * 0.45 + uTreble * 0.25);
    float gStreak = exp(-abs(gRel.y) * 58.0) * exp(-abs(gRel.x) * 3.2) * uGlare.w * (0.75 + uBeat * 0.55);
    vec3 glareTint = mix(vec3(1.0, 0.95, 0.88), uBeamColDisp[0].rgb + vec3(0.28), 0.55);
    accum += glareTint * (gRadial * 0.52 + gStreak * 0.42);

    // Aquatic caustic floor shimmer (Caustic rig)
    float causticAmt = clamp(uWaveCaustic.w, 0.0, 1.0);
    vec2 cp = uv * vec2(7.5, 5.2);
    float c1 = sin(cp.x + sin(cp.y * 1.3 + uTime * 0.72) + uTime * 0.48);
    float c2 = cos(cp.y * 1.4 - sin(cp.x * 1.15 - uTime * 0.58) + fbm * 2.5);
    float cLine = 1.0 - abs(c1 * c2);
    float cPeak = cLine * cLine * cLine * cLine * cLine * cLine;
    float floorMask = smoothstep(0.22, 0.96, uv.y);
    accum += mix(uBeamColDisp[0].rgb, vec3(0.68, 0.94, 1.0), 0.45) * cPeak * floorMask * causticAmt * 0.44;

    // Concentric optical interference wave rings (Wave rig)
    float waveAmt = clamp(uWaveCaustic.z, 0.0, 1.0);
    vec2 wRel = (uv - uWaveCaustic.xy) * aspectScale;
    float wDist = length(wRel);
    float wRings = 0.5 + 0.5 * sin(wDist * 34.0 - uTime * 2.8);
    float wSharp = wRings * wRings * wRings;
    float wEnv = exp(-wDist * 2.1) * (0.7 + uBass * 0.55 + uBeat * 0.45);
    accum += mix(uBeamColDisp[0].rgb, uBeamColDisp[1].rgb + vec3(0.25), 0.5) * wSharp * wEnv * waveAmt * 0.36;

    // Lyric readability shield (gently calms glare directly behind active lyric text)
    vec2 sRel = (uv - uShield.xy) / max(uShield.zw, vec2(0.04));
    float sMask = exp(-dot(sRel, sRel) * 1.65);
    accum *= (1.0 - sMask * clamp(uShieldStrength, 0.0, 0.78));

    // Gentle optical atmosphere veil so dark fog has subtle depth without grey wash
    vec3 mapped = accum / (1.0 + accum * 0.44);
    FragColor = vec4(clamp(mapped, vec3(0.0), vec3(1.0)), 1.0);
}
)GLSL";

// Bloom emitter seed pass: renders up to 16 soft HDR emitters (Gaussian glow / shockwave ring / 4-point star)
constexpr const char* kBloomEmitFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uAspect;
uniform float uEmitterCount;
uniform vec4 uEmitPosRad[16];  // xy=center, zw=rx,ry
uniform vec4 uEmitColInt[16];  // rgb=color, w=intensity
uniform vec4 uEmitMode[16];    // x=mode (0:glow, 1:ring, 2:star), y=softness

void main() {
    vec2 uv = vec2(vUv.x, 1.0 - vUv.y);
    vec3 sum = vec3(0.0);

    for (int i = 0; i < 16; ++i) {
        float activeMask = step(float(i) + 0.5, uEmitterCount);
        vec2 c = uEmitPosRad[i].xy;
        vec2 rad = max(uEmitPosRad[i].zw, vec2(0.008));
        vec2 d = (uv - c) / rad;
        float dist2 = dot(d, d);
        float dist = sqrt(dist2 + 0.0001);

        float mode = uEmitMode[i].x;
        float soft = clamp(uEmitMode[i].y, 0.12, 1.0);
        float isRing = step(0.5, mode) * (1.0 - step(1.5, mode));
        float isStar = step(1.5, mode);
        float isGlow = 1.0 - step(0.5, mode);

        // Mode 0: smooth Gaussian optical hotspot
        float gShape = exp(-dist2 * mix(2.6, 0.95, soft));

        // Mode 1: hollow luminous ripple / drumhead shockwave ring
        float ringDiff = (dist - 1.0) / max(0.14 * soft + 0.05, 0.06);
        float rShape = exp(-(ringDiff * ringDiff) * 2.4) * smoothstep(0.25, 0.72, dist);

        // Mode 2: 4-point diamond optical star burst
        float hRay = exp(-abs(d.y) * 9.5) * exp(-abs(d.x) * 1.45);
        float vRay = exp(-abs(d.x) * 9.5) * exp(-abs(d.y) * 1.45);
        float core = exp(-dist2 * 4.5);
        float sShape = (hRay + vRay) * 0.62 + core * 0.85;

        float energy = gShape * isGlow + rShape * isRing + sShape * isStar;
        sum += uEmitColInt[i].rgb * (uEmitColInt[i].w * energy * activeMask);
    }

    vec3 outCol = sum / (1.0 + sum * 0.25);
    FragColor = vec4(clamp(outCol, vec3(0.0), vec3(1.0)), 1.0);
}
)GLSL";

// Exact upstream bloomFilter.ts 5-tap Dual-Kawase downsample shader
constexpr const char* kKawaseDownFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uSrcTex;
uniform vec2 uHalfPixel;

void main() {
    vec3 sum = texture(uSrcTex, vUv).rgb * 4.0;
    sum += texture(uSrcTex, vUv - uHalfPixel).rgb;
    sum += texture(uSrcTex, vUv + uHalfPixel).rgb;
    sum += texture(uSrcTex, vUv + vec2(uHalfPixel.x, -uHalfPixel.y)).rgb;
    sum += texture(uSrcTex, vUv - vec2(uHalfPixel.x, -uHalfPixel.y)).rgb;
    FragColor = vec4(sum * 0.125, 1.0);
}
)GLSL";

// Exact upstream bloomFilter.ts 8-tap (1/12, 2/12) Dual-Kawase upsample + multi-scale detail blend
// + optional radial chromatic dispersion on final composite level.
constexpr const char* kKawaseUpFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uLowTex;
uniform sampler2D uDetailTex;
uniform vec2 uHalfPixel;
uniform float uDetailWeight;
uniform float uLowWeight;
uniform float uChromatic;

void main() {
    vec2 hp = uHalfPixel;
    vec3 blur = vec3(0.0);
    blur += texture(uLowTex, vUv + vec2(-hp.x * 2.0, 0.0)).rgb;
    blur += texture(uLowTex, vUv + vec2(-hp.x, hp.y)).rgb * 2.0;
    blur += texture(uLowTex, vUv + vec2(0.0, hp.y * 2.0)).rgb;
    blur += texture(uLowTex, vUv + vec2(hp.x, hp.y)).rgb * 2.0;
    blur += texture(uLowTex, vUv + vec2(hp.x * 2.0, 0.0)).rgb;
    blur += texture(uLowTex, vUv + vec2(hp.x, -hp.y)).rgb * 2.0;
    blur += texture(uLowTex, vUv + vec2(0.0, -hp.y * 2.0)).rgb;
    blur += texture(uLowTex, vUv + vec2(-hp.x, -hp.y)).rgb * 2.0;
    blur *= (1.0 / 12.0);

    vec2 radOff = (vUv - 0.5) * uChromatic;
    float dR = texture(uDetailTex, clamp(vUv + radOff, vec2(0.0), vec2(1.0))).r;
    float dG = texture(uDetailTex, vUv).g;
    float dB = texture(uDetailTex, clamp(vUv - radOff, vec2(0.0), vec2(1.0))).b;
    vec3 detail = vec3(dR, dG, dB);

    vec3 merged = detail * uDetailWeight + blur * uLowWeight;
    FragColor = vec4(clamp(merged, vec3(0.0), vec3(1.0)), 1.0);
}
)GLSL";

GLuint compileShader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint linkProgram(const char* vsSrc, const char* fsSrc) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

bool createRenderTarget(int w, int h, GLuint& outFbo, GLuint& outTex) {
    glGenTextures(1, &outTex);
    glBindTexture(GL_TEXTURE_2D, outTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &outFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, outFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

struct GlStateBackup {
    GLint activeTex = GL_TEXTURE0;
    GLint program = 0;
    GLint fbo = 0;
    GLint vao = 0;
    GLint arrayBuf = 0;
    GLint tex2d = 0;
    GLint viewport[4]{};
    GLfloat clearColor[4]{};
    GLboolean blend = GL_FALSE;
    GLboolean scissor = GL_FALSE;
    GLboolean depth = GL_FALSE;
    GLboolean cull = GL_FALSE;
    GLboolean stencil = GL_FALSE;

    void save() {
        blend = glIsEnabled(GL_BLEND);
        scissor = glIsEnabled(GL_SCISSOR_TEST);
        depth = glIsEnabled(GL_DEPTH_TEST);
        cull = glIsEnabled(GL_CULL_FACE);
        stencil = glIsEnabled(GL_STENCIL_TEST);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTex);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &arrayBuf);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2d);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clearColor);
    }

    void restore() const {
        glActiveTexture(static_cast<GLenum>(activeTex));
        glBindVertexArray(static_cast<GLuint>(vao));
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(arrayBuf));
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex2d));
        glUseProgram(static_cast<GLuint>(program));
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fbo));
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glClearColor(clearColor[0], clearColor[1], clearColor[2], clearColor[3]);
        if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        if (depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
        if (stencil) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
    }
};

} // namespace

StageGlEffects::~StageGlEffects() {
    destroy(nullptr);
}

void StageGlEffects::destroy(NVGcontext* vg) {
    if (vg) {
        if (lightNvgImg_ > 0) nvgDeleteImage(vg, lightNvgImg_);
        if (bloomNvgImg_ > 0) nvgDeleteImage(vg, bloomNvgImg_);
    }
    lightNvgImg_ = 0;
    bloomNvgImg_ = 0;

    if (lightFbo_) { glDeleteFramebuffers(1, &lightFbo_); lightFbo_ = 0; }
    if (lightTex_) { glDeleteTextures(1, &lightTex_); lightTex_ = 0; }

    for (int i = 0; i < kBloomLevels; ++i) {
        if (downFbo_[i]) { glDeleteFramebuffers(1, &downFbo_[i]); downFbo_[i] = 0; }
        if (downTex_[i]) { glDeleteTextures(1, &downTex_[i]); downTex_[i] = 0; }
    }
    for (int i = 0; i < kBloomLevels - 1; ++i) {
        if (upFbo_[i]) { glDeleteFramebuffers(1, &upFbo_[i]); upFbo_[i] = 0; }
        if (upTex_[i]) { glDeleteTextures(1, &upTex_[i]); upTex_[i] = 0; }
    }

    if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }

    if (lightProg_) { glDeleteProgram(lightProg_); lightProg_ = 0; }
    if (emitProg_)  { glDeleteProgram(emitProg_);  emitProg_ = 0; }
    if (downProg_)  { glDeleteProgram(downProg_);  downProg_ = 0; }
    if (upProg_)    { glDeleteProgram(upProg_);    upProg_ = 0; }

    glReady_ = false;
}

bool StageGlEffects::ensureGlInitialized(NVGcontext* vg) {
    if (attemptedInit_) return glReady_;
    attemptedInit_ = true;

    lightProg_ = linkProgram(kQuadVert, kLumiereFrag);
    emitProg_  = linkProgram(kQuadVert, kBloomEmitFrag);
    downProg_  = linkProgram(kQuadVert, kKawaseDownFrag);
    upProg_    = linkProgram(kQuadVert, kKawaseUpFrag);
    if (!lightProg_ || !emitProg_ || !downProg_ || !upProg_) {
        destroy(vg);
        return false;
    }

    GLint prevVao = 0, prevFbo = 0, prevTex = 0, prevArrayBuf = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);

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

    bool ok = createRenderTarget(lightW_, lightH_, lightFbo_, lightTex_);
    for (int i = 0; ok && i < kBloomLevels; ++i) {
        ok = createRenderTarget(bloomW_[i], bloomH_[i], downFbo_[i], downTex_[i]);
    }
    for (int i = 0; ok && i < kBloomLevels - 1; ++i) {
        ok = createRenderTarget(bloomW_[i], bloomH_[i], upFbo_[i], upTex_[i]);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevArrayBuf));
    glBindVertexArray(static_cast<GLuint>(prevVao));

    if (!ok) {
        destroy(vg);
        return false;
    }

    lightNvgImg_ = nvglCreateImageFromHandleGL3(
        vg, lightTex_, lightW_, lightH_, NVG_IMAGE_FLIPY | NVG_IMAGE_NODELETE);
    bloomNvgImg_ = nvglCreateImageFromHandleGL3(
        vg, upTex_[0], bloomW_[0], bloomH_[0], NVG_IMAGE_FLIPY | NVG_IMAGE_NODELETE);

    glReady_ = (lightNvgImg_ > 0 && bloomNvgImg_ > 0);
    if (!glReady_) {
        destroy(vg);
    }
    return glReady_;
}

void StageGlEffects::renderLumiereLightField(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    const LumiereLightFieldParams& params) {
    if (!vg || width <= 0.0f || height <= 0.0f || params.opacity <= 0.004f) return;

    if (!ensureGlInitialized(vg)) {
        renderLightFieldFallback(vg, x, y, width, height, params);
        return;
    }

    GlStateBackup glBackup;
    glBackup.save();

    glBindFramebuffer(GL_FRAMEBUFFER, lightFbo_);
    glViewport(0, 0, lightW_, lightH_);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(lightProg_);
    const int nBeams = std::clamp(params.beamCount, 0, LumiereLightFieldParams::kMaxBeams);
    glUniform1f(glGetUniformLocation(lightProg_, "uTime"), params.timeSec);
    glUniform1f(glGetUniformLocation(lightProg_, "uAspect"), width / std::max(height, 1.0f));
    glUniform1f(glGetUniformLocation(lightProg_, "uFogDensity"), params.fogDensity);
    glUniform1f(glGetUniformLocation(lightProg_, "uBass"), params.bassEnergy);
    glUniform1f(glGetUniformLocation(lightProg_, "uTreble"), params.trebleEnergy);
    glUniform1f(glGetUniformLocation(lightProg_, "uBeat"), params.beatImpact);
    glUniform1f(glGetUniformLocation(lightProg_, "uBeamCount"), static_cast<float>(nBeams));
    glUniform1f(glGetUniformLocation(lightProg_, "uShieldStrength"), params.shieldStrength);
    glUniform4f(glGetUniformLocation(lightProg_, "uGlare"),
                params.glareX, params.glareY, params.glareStrength, params.anamorphicStrength);
    glUniform4f(glGetUniformLocation(lightProg_, "uWaveCaustic"),
                params.waveX, params.waveY, params.waveStrength, params.causticStrength);
    glUniform4f(glGetUniformLocation(lightProg_, "uShield"),
                params.shieldX, params.shieldY, params.shieldHalfW, params.shieldHalfH);

    float posDir[LumiereLightFieldParams::kMaxBeams * 4]{};
    float shape[LumiereLightFieldParams::kMaxBeams * 4]{};
    float colDisp[LumiereLightFieldParams::kMaxBeams * 4]{};
    float fx[LumiereLightFieldParams::kMaxBeams * 4]{};
    for (int i = 0; i < LumiereLightFieldParams::kMaxBeams; ++i) {
        const auto& b = params.beams[static_cast<std::size_t>(i)];
        posDir[i * 4 + 0] = b.ox;
        posDir[i * 4 + 1] = b.oy;
        posDir[i * 4 + 2] = b.dx;
        posDir[i * 4 + 3] = b.dy;

        shape[i * 4 + 0] = b.spread;
        shape[i * 4 + 1] = b.softness;
        shape[i * 4 + 2] = b.range;
        shape[i * 4 + 3] = b.intensity;

        colDisp[i * 4 + 0] = b.r;
        colDisp[i * 4 + 1] = b.g;
        colDisp[i * 4 + 2] = b.b;
        colDisp[i * 4 + 3] = b.dispersion;

        fx[i * 4 + 0] = b.streaks;
        fx[i * 4 + 1] = b.goboType;
        fx[i * 4 + 2] = b.goboFreq;
        fx[i * 4 + 3] = 0.0f;
    }

    glUniform4fv(glGetUniformLocation(lightProg_, "uBeamPosDir"), LumiereLightFieldParams::kMaxBeams, posDir);
    glUniform4fv(glGetUniformLocation(lightProg_, "uBeamShape"), LumiereLightFieldParams::kMaxBeams, shape);
    glUniform4fv(glGetUniformLocation(lightProg_, "uBeamColDisp"), LumiereLightFieldParams::kMaxBeams, colDisp);
    glUniform4fv(glGetUniformLocation(lightProg_, "uBeamFx"), LumiereLightFieldParams::kMaxBeams, fx);

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    glBackup.restore();

    // Composite with exact hardware Screen blend (src + dst*(1 - src)) preserving dst alpha.
    // Matches CSS mix-blend-mode: screen from upstream folia-major lightField canvas.
    const float compOpacity = std::clamp(params.opacity * (params.isDaylight ? 0.58f : 1.0f), 0.0f, 1.0f);
    nvgSave(vg);
    nvgGlobalCompositeBlendFuncSeparate(
        vg, NVG_ONE, NVG_ONE_MINUS_SRC_COLOR, NVG_ZERO, NVG_ONE);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, lightNvgImg_, compOpacity));
    nvgFill(vg);
    nvgRestore(vg);
}

void StageGlEffects::renderBloomPass(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    const StageBloomEmitter* emitters,
    int emitterCount,
    float opacity,
    float chromaticDispersion,
    bool isDaylight) {
    if (!vg || !emitters || emitterCount <= 0 || width <= 0.0f || height <= 0.0f || opacity <= 0.004f) {
        return;
    }

    if (!ensureGlInitialized(vg)) {
        renderBloomFallback(vg, x, y, width, height, emitters, emitterCount, opacity);
        return;
    }

    const int nEmit = std::clamp(emitterCount, 0, kMaxBloomEmitters);

    GlStateBackup glBackup;
    glBackup.save();

    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(vao_);

    // Step 1: Seed HDR bloom emitters into level 0 (320x180)
    glBindFramebuffer(GL_FRAMEBUFFER, downFbo_[0]);
    glViewport(0, 0, bloomW_[0], bloomH_[0]);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(emitProg_);
    glUniform1f(glGetUniformLocation(emitProg_, "uAspect"), width / std::max(height, 1.0f));
    glUniform1f(glGetUniformLocation(emitProg_, "uEmitterCount"), static_cast<float>(nEmit));

    float posRad[kMaxBloomEmitters * 4]{};
    float colInt[kMaxBloomEmitters * 4]{};
    float modeBuf[kMaxBloomEmitters * 4]{};
    for (int i = 0; i < nEmit; ++i) {
        posRad[i * 4 + 0] = emitters[i].x;
        posRad[i * 4 + 1] = emitters[i].y;
        posRad[i * 4 + 2] = emitters[i].rx;
        posRad[i * 4 + 3] = emitters[i].ry;

        colInt[i * 4 + 0] = emitters[i].r;
        colInt[i * 4 + 1] = emitters[i].g;
        colInt[i * 4 + 2] = emitters[i].b;
        colInt[i * 4 + 3] = emitters[i].intensity;

        modeBuf[i * 4 + 0] = emitters[i].ringMode;
        modeBuf[i * 4 + 1] = emitters[i].softness;
        modeBuf[i * 4 + 2] = 0.0f;
        modeBuf[i * 4 + 3] = 0.0f;
    }
    glUniform4fv(glGetUniformLocation(emitProg_, "uEmitPosRad"), kMaxBloomEmitters, posRad);
    glUniform4fv(glGetUniformLocation(emitProg_, "uEmitColInt"), kMaxBloomEmitters, colInt);
    glUniform4fv(glGetUniformLocation(emitProg_, "uEmitMode"), kMaxBloomEmitters, modeBuf);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    // Step 2: 3 Dual-Kawase 5-tap downsample passes (0->1->2->3)
    glUseProgram(downProg_);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(glGetUniformLocation(downProg_, "uSrcTex"), 0);
    for (int lvl = 1; lvl < kBloomLevels; ++lvl) {
        glBindFramebuffer(GL_FRAMEBUFFER, downFbo_[lvl]);
        glViewport(0, 0, bloomW_[lvl], bloomH_[lvl]);
        glBindTexture(GL_TEXTURE_2D, downTex_[lvl - 1]);
        glUniform2f(glGetUniformLocation(downProg_, "uHalfPixel"),
                    0.5f / static_cast<float>(bloomW_[lvl - 1]),
                    0.5f / static_cast<float>(bloomH_[lvl - 1]));
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    // Step 3: 3 Dual-Kawase 8-tap tent upsample passes (3->up2 -> up1 -> up0)
    glUseProgram(upProg_);
    glUniform1i(glGetUniformLocation(upProg_, "uLowTex"), 0);
    glUniform1i(glGetUniformLocation(upProg_, "uDetailTex"), 1);

    for (int lvl = kBloomLevels - 2; lvl >= 0; --lvl) {
        glBindFramebuffer(GL_FRAMEBUFFER, upFbo_[lvl]);
        glViewport(0, 0, bloomW_[lvl], bloomH_[lvl]);

        const GLuint lowTex = (lvl == kBloomLevels - 2) ? downTex_[lvl + 1] : upTex_[lvl + 1];
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, lowTex);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, downTex_[lvl]);

        glUniform2f(glGetUniformLocation(upProg_, "uHalfPixel"),
                    0.5f / static_cast<float>(bloomW_[lvl + 1]),
                    0.5f / static_cast<float>(bloomH_[lvl + 1]));
        glUniform1f(glGetUniformLocation(upProg_, "uDetailWeight"), lvl == 0 ? 0.42f : 0.36f);
        glUniform1f(glGetUniformLocation(upProg_, "uLowWeight"), lvl == 0 ? 0.78f : 0.72f);
        glUniform1f(glGetUniformLocation(upProg_, "uChromatic"), lvl == 0 ? chromaticDispersion : 0.0f);

        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    glBackup.restore();

    const float compOpacity = std::clamp(opacity * (isDaylight ? 0.52f : 1.0f), 0.0f, 1.0f);
    nvgSave(vg);
    nvgGlobalCompositeBlendFuncSeparate(
        vg, NVG_ONE, NVG_ONE_MINUS_SRC_COLOR, NVG_ZERO, NVG_ONE);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, bloomNvgImg_, compOpacity));
    nvgFill(vg);
    nvgRestore(vg);
}

void StageGlEffects::renderLightFieldFallback(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    const LumiereLightFieldParams& params) {
    nvgSave(vg);
    const int n = std::clamp(params.beamCount, 0, LumiereLightFieldParams::kMaxBeams);
    for (int i = 0; i < n; ++i) {
        const auto& b = params.beams[static_cast<std::size_t>(i)];
        const float ox = x + b.ox * width;
        const float oy = y + b.oy * height;
        const float len = b.range * std::max(width, height) * 0.7f;
        const float ex = ox + b.dx * len;
        const float ey = oy + b.dy * len;
        const float px = -b.dy * len * b.spread;
        const float py = b.dx * len * b.spread;
        const float alpha = std::clamp(b.intensity * params.opacity * 0.22f, 0.0f, 0.36f);
        NVGpaint grad = nvgLinearGradient(
            vg, ox, oy, ex, ey,
            nvgRGBAf(b.r, b.g, b.b, alpha),
            nvgRGBAf(b.r, b.g, b.b, 0.0f));
        nvgBeginPath(vg);
        nvgMoveTo(vg, ox, oy);
        nvgLineTo(vg, ex - px, ey - py);
        nvgLineTo(vg, ex + px, ey + py);
        nvgClosePath(vg);
        nvgFillPaint(vg, grad);
        nvgFill(vg);
    }
    nvgRestore(vg);
}

void StageGlEffects::renderBloomFallback(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    const StageBloomEmitter* emitters,
    int emitterCount,
    float opacity) {
    nvgSave(vg);
    const int n = std::clamp(emitterCount, 0, kMaxBloomEmitters);
    for (int i = 0; i < n; ++i) {
        const auto& e = emitters[i];
        const float cx = x + e.x * width;
        const float cy = y + e.y * height;
        const float r = std::max(e.rx * width, e.ry * height) * 1.4f;
        const float a = std::clamp(e.intensity * opacity * 0.32f, 0.0f, 0.50f);
        NVGpaint p = nvgRadialGradient(
            vg, cx, cy, r * 0.08f, r,
            nvgRGBAf(e.r, e.g, e.b, a),
            nvgRGBAf(e.r, e.g, e.b, 0.0f));
        nvgBeginPath(vg);
        nvgCircle(vg, cx, cy, r);
        nvgFillPaint(vg, p);
        nvgFill(vg);
    }
    nvgRestore(vg);
}

} // namespace folia::app
