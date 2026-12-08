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

// Pass 1 of chthollyphile/folia-major Metaphor (隐喻):
// Accumulates up to 24 organic ink metaballs, rings, dashed rules & sine waves into
// R = primary ink, G = halftone fringe cloud, B = accent ink (strictly Maxwell-safe single-exit).
constexpr const char* kMetaphorFieldFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uTime;
uniform float uAspect;
uniform float uShapeCount;
uniform vec4 uShapePosScale[24];    // xy=pos, zw=sx, sy
uniform vec4 uShapeRotKindParam[24];// x=cosRot, y=sinRot, z=kind, w=param
uniform vec4 uShapeMix[24];         // x=inkR, y=toneG, z=accentB, w=unused

void main() {
    vec2 uv = vec2(vUv.x, 1.0 - vUv.y);
    vec2 wPos = vec2((uv.x - 0.5) * uAspect, uv.y - 0.5);
    float tq = floor(uTime * 8.0) / 8.0;

    // Shared world hand-drawn paper wobble field (from metaphorShaders.ts)
    vec2 shake = vec2(
        sin(wPos.y * 5.2 + tq * 0.7) + sin(wPos.x * 3.1 - tq * 0.45),
        sin(wPos.x * 4.4 - tq * 0.6) + sin(wPos.y * 3.7 + tq * 0.5)
    ) * 0.0022;

    vec3 field = vec3(0.0);

    for (int i = 0; i < 24; ++i) {
        float activeMask = step(float(i) + 0.5, uShapeCount);
        vec2 pos = uShapePosScale[i].xy;
        vec2 sc = max(uShapePosScale[i].zw, vec2(0.002));
        float c = uShapeRotKindParam[i].x;
        float s = uShapeRotKindParam[i].y;
        float kind = uShapeRotKindParam[i].z;
        float param = uShapeRotKindParam[i].w;
        vec3 mx = uShapeMix[i].xyz;

        vec2 rel = (uv - pos) * vec2(uAspect, 1.0) + shake;
        vec2 L = vec2(rel.x * c + rel.y * s, -rel.x * s + rel.y * c);

        float isBlob = 1.0 - step(0.5, kind);
        float isRing = step(0.5, kind) * (1.0 - step(1.5, kind));
        float isBar  = step(1.5, kind) * (1.0 - step(2.5, kind));
        float isWave = step(2.5, kind);

        // Kind 0: soft fusing metaball (k^3 * 1.45 merges organically past threshold 0.5)
        vec2 q = L / sc;
        float k = max(0.0, 1.0 - dot(q, q));
        float k2 = k * k;
        float blobCore = k2 * k * 1.45;
        float blobHalo = k2 * 0.58;

        // Kind 1: fine orbit / detector ring
        float rBand = abs(length(q) - 0.88);
        float ringCore = 1.0 - smoothstep(0.015, 0.038, rBand);
        float ringHalo = 1.0 - smoothstep(0.024, 0.14, rBand);

        // Kind 2: straight or dashed editorial rule
        float barD = max(abs(L.y), abs(L.x) - sc.x + sc.y);
        float dashN = max(param, 1.0);
        float dashCut = mix(1.0, step(fract((L.x / sc.x * 0.5 + 0.5) * dashN + 0.25), 0.55), step(0.5, param));
        float barCore = (1.0 - smoothstep(sc.y * 0.35, sc.y * 1.35, barD)) * dashCut;
        float barHalo = (1.0 - smoothstep(sc.y, sc.y + 0.042, barD)) * dashCut * 0.52;

        // Kind 3: Feynman photon / standing sine wave
        float wHalf = max(param, 2.0);
        float phase = 1.5708 * wHalf * (L.x / sc.x + 1.0);
        float wAmp = sc.y * 0.72;
        float wD = abs(L.y - wAmp * sin(phase));
        float wCut = step(abs(L.x), sc.x);
        float waveCore = (1.0 - smoothstep(0.005, 0.015, wD)) * wCut;
        float waveHalo = (1.0 - smoothstep(0.012, 0.045, wD)) * wCut * 0.48;

        float core = blobCore * isBlob + ringCore * isRing + barCore * isBar + waveCore * isWave;
        float halo = blobHalo * isBlob + ringHalo * isRing + barHalo * isBar + waveHalo * isWave;

        float inked = min(1.0, mx.x + mx.z);
        float addR = core * mx.x;
        float addG = halo * max(inked, mx.y) + core * mx.y * 0.65;
        float addB = core * mx.z;
        field += vec3(addR, addG, addB) * activeMask;
    }

    FragColor = vec4(clamp(field, vec3(0.0), vec3(1.0)), 1.0);
}
)GLSL";

// Pass 2 of chthollyphile/folia-major Metaphor (隐喻):
// Fullscreen printmaking develop pass: 8fps flow-field warp, sandpaper rough threshold,
// rotated circular halftone screen, corner vignette & crop marks, 6fps sandpaper grain & specks.
constexpr const char* kMetaphorDevelopFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uField;
uniform vec2 uRes;
uniform float uTime;
uniform float uFlow;
uniform float uGrain;
uniform float uDot;
uniform float uAngle;
uniform float uFlood;
uniform float uInvert;
uniform float uSeed;
uniform float uSeeThrough;
uniform vec3 uPaper;
uniform vec3 uInk;
uniform vec3 uAccent;
uniform vec3 uTone;

void main() {
    vec2 uvTop = vec2(vUv.x, 1.0 - vUv.y);
    vec2 frag = uvTop * uRes;
    float aspect = uRes.x / max(uRes.y, 1.0);
    vec2 p = vec2(uvTop.x * aspect, uvTop.y);

    // 8fps cel-animation flow-field clock & 6fps sandpaper grain clock
    float tq = floor(uTime * 8.0) / 8.0;
    float beat = floor(uTime * 6.0);

    // Inlined 2-layer flow-field value noise (no helper calls, Maxwell-safe)
    vec2 n1a = p * 3.2 + vec2(0.0, tq * 0.16);
    vec2 i1a = floor(n1a);
    vec2 f1a = fract(n1a);
    f1a = f1a * f1a * (3.0 - 2.0 * f1a);
    vec3 q00 = fract(vec3(i1a.xyx) * 0.1031); q00 += dot(q00, q00.yzx + 33.33); float h00 = fract((q00.x + q00.y) * q00.z);
    vec3 q10 = fract(vec3((i1a + vec2(1.0, 0.0)).xyx) * 0.1031); q10 += dot(q10, q10.yzx + 33.33); float h10 = fract((q10.x + q10.y) * q10.z);
    vec3 q01 = fract(vec3((i1a + vec2(0.0, 1.0)).xyx) * 0.1031); q01 += dot(q01, q01.yzx + 33.33); float h01 = fract((q01.x + q01.y) * q01.z);
    vec3 q11 = fract(vec3((i1a + vec2(1.0, 1.0)).xyx) * 0.1031); q11 += dot(q11, q11.yzx + 33.33); float h11 = fract((q11.x + q11.y) * q11.z);
    float vnX = mix(mix(h00, h10, f1a.x), mix(h01, h11, f1a.x), f1a.y);

    vec2 n1b = p * 3.2 + vec2(17.3, -tq * 0.13);
    vec2 i1b = floor(n1b);
    vec2 f1b = fract(n1b);
    f1b = f1b * f1b * (3.0 - 2.0 * f1b);
    vec3 r00 = fract(vec3(i1b.xyx) * 0.1031); r00 += dot(r00, r00.yzx + 33.33); float g00 = fract((r00.x + r00.y) * r00.z);
    vec3 r10 = fract(vec3((i1b + vec2(1.0, 0.0)).xyx) * 0.1031); r10 += dot(r10, r10.yzx + 33.33); float g10 = fract((r10.x + r10.y) * r10.z);
    vec3 r01 = fract(vec3((i1b + vec2(0.0, 1.0)).xyx) * 0.1031); r01 += dot(r01, r01.yzx + 33.33); float g01 = fract((r01.x + r01.y) * r01.z);
    vec3 r11 = fract(vec3((i1b + vec2(1.0, 1.0)).xyx) * 0.1031); r11 += dot(r11, r11.yzx + 33.33); float g11 = fract((r11.x + r11.y) * r11.z);
    float vnY = mix(mix(g00, g10, f1b.x), mix(g01, g11, f1b.x), f1b.y);

    vec2 warp = (vec2(vnX, vnY) - 0.5) * 0.026 * uFlow;
    warp.x /= aspect;
    vec2 sampleUv = clamp(vUv + vec2(warp.x, -warp.y), vec2(0.002), vec2(0.998));
    vec4 field = texture(uField, sampleUv);

    // Sandpaper rough edge threshold
    vec2 rfCell = floor(frag * 0.85) + vec2(uSeed * 13.0, uSeed * 29.0);
    vec3 rfQ = fract(vec3(rfCell.xyx) * 0.1031); rfQ += dot(rfQ, rfQ.yzx + 33.33);
    float rfH = fract((rfQ.x + rfQ.y) * rfQ.z);
    float rough = (vnX - 0.5) * 0.14 + (rfH - 0.5) * 0.10;
    float threshold = 0.5 + rough * uGrain;

    float inkField = field.r + uFlood;
    float ink = smoothstep(threshold - 0.032, threshold + 0.032, inkField);
    float accent = smoothstep(threshold - 0.032, threshold + 0.032, field.b);

    // Rotated circular halftone dot screen (with soft corner vignette cloud)
    vec2 centered = uvTop - 0.5;
    float vignette = smoothstep(0.42, 1.0, length(centered) * 1.32);
    float tone = clamp(field.g * 0.92 + (field.r + field.b) * 0.45 + vignette * 0.28, 0.0, 1.0);
    float ca = cos(uAngle);
    float sa = sin(uAngle);
    float dotPx = max(uDot, 2.5);
    vec2 grid = vec2(frag.x * ca - frag.y * sa, frag.x * sa + frag.y * ca) / dotPx;
    float radius = sqrt(max(tone, 0.0)) * 0.56;
    float soft = 0.9 / dotPx;
    float dots = (1.0 - smoothstep(radius - soft, radius + soft, length(fract(grid) - 0.5))) * step(0.015, tone);

    vec3 paper = mix(uPaper, uInk, uInvert);
    vec3 inkColor = mix(uInk, uPaper, uInvert);
    vec3 color = mix(paper, mix(paper, uTone, 0.80), dots);
    color = mix(color, uAccent, accent);
    color = mix(color, mix(uAccent, inkColor, 0.40), dots * accent * smoothstep(0.82, 1.0, field.g));
    color = mix(color, inkColor, ink);

    // Screen-pinned editorial crop marks at the 4 corners
    vec2 edge = min(frag, uRes - frag);
    float mark = max(
        step(abs(edge.x - 20.0), 0.9) * step(20.0, edge.y) * step(edge.y, 38.0),
        step(abs(edge.y - 20.0), 0.9) * step(20.0, edge.x) * step(edge.x, 38.0));
    color = mix(color, inkColor, mark * 0.85);

    // 6fps sandpaper grain + ink/paper dust specks
    vec2 fgCell = floor(frag / 1.5) + vec2(beat * 7.13 + uSeed * 3.0, beat * 4.31);
    vec3 fgQ = fract(vec3(fgCell.xyx) * 0.1031); fgQ += dot(fgQ, fgQ.yzx + 33.33);
    float fine = fract((fgQ.x + fgQ.y) * fgQ.z);

    vec2 spCell = floor(frag / 2.2) + vec2(beat * 3.7 + 0.5, beat * 5.9);
    vec3 spQ = fract(vec3(spCell.xyx) * 0.1031); spQ += dot(spQ, spQ.yzx + 33.33);
    float speck = step(0.988, fract((spQ.x + spQ.y) * spQ.z));

    color *= 1.0 + ((fine - 0.5) * 0.20 + (vnY - 0.5) * 0.09) * uGrain;
    color = mix(color, mix(inkColor, paper, ink), speck * 0.52 * min(uGrain, 1.5));

    float alpha = mix(1.0, max(max(ink, accent), max(max(dots * 0.82, mark), uInvert)), uSeeThrough);
    FragColor = vec4(clamp(color, vec3(0.0), vec3(1.0)), clamp(alpha, 0.0, 1.0));
}
)GLSL";

// 1:1 Maxwell-safe branchless port of upstream sonnet/sonnetLensFilter.ts:
// Radial barrel distortion + screen-space chromatic dispersion with neutral thin-stroke core preservation.
constexpr const char* kLensDistortFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uSrcTex;
uniform float uAspect;
uniform float uDistortion;
uniform float uDispersion;

void main() {
    vec2 centered = vUv - 0.5;
    centered.x *= uAspect;
    float r2 = dot(centered, centered);
    float curvature = uDistortion * 0.32;
    float radialScale = 1.0 - curvature * r2 + curvature * 0.16 * r2 * r2;
    vec2 lensCentered = centered * radialScale;
    lensCentered.x /= max(uAspect, 0.25);
    vec2 lensUv = lensCentered + 0.5;

    float radius = sqrt(max(r2, 1e-6));
    vec2 radialDir = (centered / radius) * step(0.0002, radius);
    float edgeWeight = smoothstep(0.12, 0.90, radius);
    vec2 disp = radialDir * uDispersion * 0.012 * edgeWeight;
    disp.x /= max(uAspect, 0.25);

    vec2 uvC = lensUv;
    vec2 uvR = lensUv + disp;
    vec2 uvB = lensUv - disp;
    float inC = step(0.0, uvC.x) * step(uvC.x, 1.0) * step(0.0, uvC.y) * step(uvC.y, 1.0);
    float inR = step(0.0, uvR.x) * step(uvR.x, 1.0) * step(0.0, uvR.y) * step(uvR.y, 1.0);
    float inB = step(0.0, uvB.x) * step(uvB.x, 1.0) * step(0.0, uvB.y) * step(uvB.y, 1.0);

    vec4 cSamp = texture(uSrcTex, clamp(uvC, vec2(0.001), vec2(0.999))) * inC;
    vec4 rSamp = texture(uSrcTex, clamp(uvR, vec2(0.001), vec2(0.999))) * inR;
    vec4 bSamp = texture(uSrcTex, clamp(uvB, vec2(0.001), vec2(0.999))) * inB;

    float alpha = max(cSamp.a, max(rSamp.a, bSamp.a));
    float coreWeight = 0.84 - clamp(uDispersion, 0.0, 1.0) * 0.18;
    vec3 separated = vec3(rSamp.r, cSamp.g, bSamp.b);
    vec3 color = max(cSamp.rgb * coreWeight, separated);
    FragColor = vec4(clamp(color, vec3(0.0), vec3(1.0)), clamp(alpha, 0.0, 1.0));
}
)GLSL";

// 1:1 Maxwell-safe branchless port of upstream sonnet/sonnetGlitchFilter.ts:
// Monochrome-safe 14-band coarse + 58-band fine horizontal slice tear & luminance rip.
constexpr const char* kGlitchTearFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uSrcTex;
uniform float uAmount;
uniform float uSeed;

void main() {
    float coarseBand = floor(vUv.y * 14.0);
    float fineBand = floor(vUv.y * 58.0);
    float coarseNoise = fract(sin(dot(vec2(coarseBand, uSeed), vec2(12.9898, 78.233))) * 43758.5453);
    float fineNoise   = fract(sin(dot(vec2(fineBand + 41.0, uSeed * 1.37), vec2(12.9898, 78.233))) * 43758.5453);
    float coarseGate  = step(0.58, coarseNoise);
    float fineGate    = step(0.88, fineNoise);

    float cShiftRand = fract(sin(dot(vec2(coarseBand + 17.0, uSeed), vec2(12.9898, 78.233))) * 43758.5453);
    float fShiftRand = fract(sin(dot(vec2(fineBand + 73.0, uSeed * 1.37), vec2(12.9898, 78.233))) * 43758.5453);
    float coarseShift = (cShiftRand * 2.0 - 1.0) * coarseGate * uAmount * 0.10;
    float fineShift   = (fShiftRand * 2.0 - 1.0) * fineGate * uAmount * 0.037;

    vec2 sampleUv = clamp(vec2(vUv.x + coarseShift + fineShift, vUv.y), vec2(0.001), vec2(0.999));
    vec4 col = texture(uSrcTex, sampleUv);
    float tear = (coarseGate * (coarseNoise - 0.58) + fineGate * 0.12) * uAmount;
    col.rgb = clamp(col.rgb * (1.0 + tear * 0.42), vec3(0.0), vec3(1.0));
    FragColor = col;
}
)GLSL";

// 1:1 Maxwell-safe branchless port of upstream tempera/temperaDifferenceFilter.ts:
// 5-tap Rec.709 backdrop luminance sampling + ink/paper contrast inversion + 4-stop luminance-matched hue ramp.
constexpr const char* kDifferenceFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uFgTex;
uniform sampler2D uBgTex;
uniform vec2 uTexelSize;
uniform vec3 uInkColor;
uniform vec3 uPaperColor;
uniform float uInkLum;
uniform float uPaperLum;
uniform float uBias;
uniform vec3 uTintA;
uniform vec3 uTintB;
uniform vec3 uTintC;
uniform vec3 uTintD;
uniform float uTintAmount;

void main() {
    vec4 front = texture(uFgTex, vUv);
    vec2 t = uTexelSize * 1.5;

    vec4 b0 = texture(uBgTex, vUv);
    vec4 b1 = texture(uBgTex, clamp(vUv + t, vec2(0.001), vec2(0.999)));
    vec4 b2 = texture(uBgTex, clamp(vUv - t, vec2(0.001), vec2(0.999)));
    vec4 b3 = texture(uBgTex, clamp(vUv + vec2(t.x, -t.y), vec2(0.001), vec2(0.999)));
    vec4 b4 = texture(uBgTex, clamp(vUv + vec2(-t.x, t.y), vec2(0.001), vec2(0.999)));

    vec3 lumaW = vec3(0.2126, 0.7152, 0.0722);
    float l0 = mix(uPaperLum, dot(b0.rgb / max(b0.a, 1e-4), lumaW), clamp(b0.a * 3.0, 0.0, 1.0));
    float l1 = mix(uPaperLum, dot(b1.rgb / max(b1.a, 1e-4), lumaW), clamp(b1.a * 3.0, 0.0, 1.0));
    float l2 = mix(uPaperLum, dot(b2.rgb / max(b2.a, 1e-4), lumaW), clamp(b2.a * 3.0, 0.0, 1.0));
    float l3 = mix(uPaperLum, dot(b3.rgb / max(b3.a, 1e-4), lumaW), clamp(b3.a * 3.0, 0.0, 1.0));
    float l4 = mix(uPaperLum, dot(b4.rgb / max(b4.a, 1e-4), lumaW), clamp(b4.a * 3.0, 0.0, 1.0));
    float lum = l0 * 0.40 + (l1 + l2 + l3 + l4) * 0.15;

    float distPaper = abs(lum - uPaperLum);
    float distInk = abs(lum - uInkLum);
    vec3 tone = mix(uInkColor, uPaperColor, step(distInk + uBias, distPaper));

    // Branchless 4-stop horizontal hue ramp matched to the chosen contrast luminance
    float scaled = clamp(vUv.x, 0.0, 1.0) * 3.0;
    vec3 seg0 = mix(uTintA, uTintB, clamp(scaled, 0.0, 1.0));
    vec3 seg1 = mix(uTintB, uTintC, clamp(scaled - 1.0, 0.0, 1.0));
    vec3 seg2 = mix(uTintC, uTintD, clamp(scaled - 2.0, 0.0, 1.0));
    vec3 tint = mix(mix(seg0, seg1, step(1.0, scaled)), seg2, step(2.0, scaled));

    float tintLum = max(dot(tint, lumaW), 1e-3);
    float toneLum = dot(tone, lumaW);
    vec3 matched = clamp(tint * (toneLum / tintLum), vec3(0.0), vec3(1.0));
    tone = mix(tone, matched, clamp(uTintAmount, 0.0, 1.0));

    FragColor = vec4(tone * front.a, front.a);
}
)GLSL";

// 1:1 Maxwell-safe GPU Kawase soft-focus blur pass (styleTransition/softFocus.ts)
constexpr const char* kSoftFocusFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform sampler2D uSrcTex;
uniform vec2 uTexelSize;
uniform float uBlurPx;
uniform float uScale;

void main() {
    float invScale = 1.0 / max(uScale, 0.5);
    vec2 baseUv = clamp((vUv - 0.5) * invScale + 0.5, vec2(0.002), vec2(0.998));
    vec2 r1 = uTexelSize * uBlurPx;
    vec2 r2 = r1 * 0.70710678;

    vec4 acc = texture(uSrcTex, baseUv) * 0.24;
    acc += texture(uSrcTex, clamp(baseUv + vec2( r1.x, 0.0),  vec2(0.002), vec2(0.998))) * 0.10;
    acc += texture(uSrcTex, clamp(baseUv + vec2(-r1.x, 0.0),  vec2(0.002), vec2(0.998))) * 0.10;
    acc += texture(uSrcTex, clamp(baseUv + vec2(0.0,  r1.y),  vec2(0.002), vec2(0.998))) * 0.10;
    acc += texture(uSrcTex, clamp(baseUv + vec2(0.0, -r1.y),  vec2(0.002), vec2(0.998))) * 0.10;
    acc += texture(uSrcTex, clamp(baseUv + vec2( r2.x,  r2.y), vec2(0.002), vec2(0.998))) * 0.09;
    acc += texture(uSrcTex, clamp(baseUv + vec2(-r2.x,  r2.y), vec2(0.002), vec2(0.998))) * 0.09;
    acc += texture(uSrcTex, clamp(baseUv + vec2( r2.x, -r2.y), vec2(0.002), vec2(0.998))) * 0.09;
    acc += texture(uSrcTex, clamp(baseUv + vec2(-r2.x, -r2.y), vec2(0.002), vec2(0.998))) * 0.09;

    // Gentle airy soft-focus lift matching CSS blur(8px) glow
    vec3 lifted = clamp(acc.rgb * 1.04 + vec3(0.015), vec3(0.0), vec3(1.0));
    FragColor = vec4(lifted, acc.a);
}
)GLSL";

// Phase 3 Nebbia (雾笺) Maxwell-safe GPU shader:
// Rainy-night bus window bokeh / dream-sea jellyfish aquarium + frosted condensation fog +
// dual warm spotlight beams tracking the singing cursor + gliding raindrop refraction trails.
constexpr const char* kNebbiaGlassFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uTime;
uniform float uAspect;
uniform vec2 uSpot;        // Active singing/writing cursor (0..1)
uniform float uWipe;       // [0..1] horizontal clear-glass wipe progress
uniform float uBreathFog;  // [0..1] warm breath mist bloom on line yield
uniform float uRain;       // [0..1] raindrop density
uniform float uBeat;
uniform float uVocal;
uniform float uAquarium;   // 0: rainy night street bokeh, 1: dream-sea aquarium
uniform vec3 uAccent;
uniform vec3 uSecondary;
uniform vec3 uBg;
uniform float uDaylight;

void main() {
    vec2 uv = vec2(vUv.x, 1.0 - vUv.y);
    vec2 p = vec2((uv.x - 0.5) * uAspect, uv.y - 0.5);
    float dayMask = clamp(uDaylight, 0.0, 1.0);
    float aquaMask = clamp(uAquarium, 0.0, 1.0);

    // 1) Outside window backdrop: rainy-night neon street bokeh OR deep bioluminescent aquarium
    vec3 nightBase = mix(uBg * 0.55 + vec3(0.015, 0.025, 0.055), uBg * 0.85 + vec3(0.04, 0.03, 0.07), uv.y);
    vec3 aquaBase  = mix(vec3(0.015, 0.045, 0.105), vec3(0.03, 0.09, 0.18), uv.y);
    vec3 outside = mix(nightBase, aquaBase, aquaMask);

    // 7 drifting neon bokeh streetlamps / jellyfish domes outside the glass
    vec3 bokehSum = vec3(0.0);
    for (int i = 0; i < 7; ++i) {
        float fi = float(i);
        float h1 = fract(sin(fi * 127.1 + 3.1) * 43758.5453);
        float h2 = fract(sin(fi * 269.5 + 7.7) * 43758.5453);
        float h3 = fract(sin(fi * 419.2 + 1.9) * 43758.5453);
        float speed = mix(0.045 + h1 * 0.055, 0.014 + h1 * 0.022, aquaMask);
        float bx = fract(h2 - uTime * speed) * 1.4 - 0.2;
        float by = mix(0.24 + h3 * 0.54, 0.20 + h3 * 0.58 + sin(uTime * (0.7 + h1) + fi) * 0.06, aquaMask);
        vec2 dp = (uv - vec2(bx, by)) * vec2(uAspect, 1.0);
        float rad = mix(0.055 + h1 * 0.075, 0.070 + h1 * 0.065, aquaMask);
        float disc = smoothstep(rad * 1.45, rad * 0.15, length(dp));
        float ring = smoothstep(rad * 1.15, rad * 0.72, abs(length(dp) - rad * 0.55)) * 0.35;
        vec3 bCol = mix(
            mix(vec3(1.0, 0.72, 0.34), uSecondary, step(0.45, h3)),
            mix(uAccent, vec3(0.32, 0.92, 0.88), step(0.50, h3)),
            aquaMask);
        bokehSum += bCol * (disc * 0.52 + ring) * (0.65 + 0.35 * sin(uTime * 1.4 + fi * 2.1));
    }
    outside += bokehSum * (0.78 + uBeat * 0.24);
    vec3 dayOutside = mix(vec3(0.76, 0.82, 0.89), vec3(0.88, 0.91, 0.95), uv.y) + bokehSum * 0.28;
    outside = mix(outside, dayOutside, dayMask);

    // 2) Frosted condensation fog + horizontal wiped lyric trail + dual spotlight tracking cursor
    float wipeLeft = 0.14;
    float wipeRight = 0.14 + 0.72 * clamp(uWipe, 0.04, 1.0);
    float inWipeX = smoothstep(wipeLeft - 0.05, wipeLeft + 0.04, uv.x) * (1.0 - smoothstep(wipeRight - 0.03, wipeRight + 0.06, uv.x));
    float wipeBandY = exp(-((uv.y - uSpot.y) * (uv.y - uSpot.y)) / 0.0085);
    float wipedClear = clamp(inWipeX * wipeBandY * 0.88, 0.0, 0.92);

    // Dual warm spotlight cones aimed toward active cursor tip
    vec2 dSpot = (uv - uSpot) * vec2(uAspect, 1.0);
    float spotGlow = exp(-dot(dSpot, dSpot) * 10.5) * (0.72 + uVocal * 0.35);
    vec2 beamA = uv - vec2(0.12, -0.05);
    vec2 dirA = normalize(uSpot - vec2(0.12, -0.05) + vec2(0.001));
    float coneA = exp(-abs(beamA.x * dirA.y - beamA.y * dirA.x) * 9.5) * smoothstep(1.2, 0.0, length(dSpot));
    vec2 beamB = uv - vec2(0.88, -0.05);
    vec2 dirB = normalize(uSpot - vec2(0.88, -0.05) + vec2(0.001));
    float coneB = exp(-abs(beamB.x * dirB.y - beamB.y * dirB.x) * 9.5) * smoothstep(1.2, 0.0, length(dSpot));

    float frostWave = 0.5 + 0.5 * sin(p.x * 6.5 + sin(p.y * 5.2 + uTime * 0.18)) * cos(p.y * 7.2 - p.x * 3.1);
    float fogBase = clamp(0.68 + frostWave * 0.14 + uBreathFog * 0.30 - wipedClear * 0.76 - spotGlow * 0.38, 0.08, 0.94);
    vec3 fogTint = mix(vec3(0.16, 0.21, 0.29), vec3(0.95, 0.97, 0.99), dayMask);
    vec3 glassCol = mix(outside, mix(outside * 0.55 + fogTint * 0.45, fogTint, 0.52), fogBase);

    // 3) Gliding condensation raindrops with glossy highlights & vertical streaks
    vec2 rGrid = vec2(uv.x * 26.0, uv.y * 8.0);
    float colId = floor(rGrid.x);
    float colRnd = fract(sin(colId * 91.7 + 13.3) * 43758.5453);
    float dropFlow = rGrid.y - uTime * (0.28 + colRnd * 0.42) - colRnd * 10.0;
    float cellId = floor(dropFlow);
    float cellRnd = fract(sin(dot(vec2(colId, cellId), vec2(127.1, 311.7))) * 43758.5453);
    vec2 cellUv = vec2(fract(rGrid.x) - 0.5, fract(dropFlow) - 0.5);
    float dropExist = step(1.0 - clamp(uRain * 0.72, 0.15, 0.75), cellRnd);
    float dropXOff = sin(dropFlow * 2.1 + colRnd * 6.28) * 0.16;
    vec2 dDrop = vec2((cellUv.x - dropXOff) * 1.6, cellUv.y * 0.95);
    float dropBody = smoothstep(0.24, 0.08, length(dDrop)) * dropExist;
    float dropGlint = smoothstep(0.11, 0.02, length(dDrop + vec2(0.05, 0.08))) * dropExist;
    float dripTrail = smoothstep(0.11, 0.01, abs(cellUv.x - dropXOff)) * smoothstep(0.0, -0.48, cellUv.y) * dropExist * 0.28;

    glassCol = mix(glassCol, outside * 1.18, clamp(dropBody * 0.75 + dripTrail, 0.0, 0.85));
    glassCol += vec3(0.92, 0.96, 1.0) * dropGlint * (0.55 - dayMask * 0.25);

    // Warm dual spotlight atmospheric sheen on glass surface
    vec3 spotColor = mix(mix(vec3(1.0, 0.88, 0.72), uAccent, 0.35), uAccent, aquaMask);
    glassCol += spotColor * (spotGlow * 0.24 + (coneA + coneB) * 0.11) * (1.0 - dayMask * 0.55);

    // Subtle rain-window vignette
    float vig = 1.0 - smoothstep(0.42, 1.18, length(p));
    glassCol *= mix(0.64, 1.0, vig);

    FragColor = vec4(clamp(glassCol, vec3(0.0), vec3(1.0)), 1.0);
}
)GLSL";

// Phase 3 Diorama (镜台) Maxwell-safe GPU shader:
// 3D perspective water-mirror floor, converging perspective grid, glowing horizon mist,
// and up to 6 live expanding beat/downbeat concentric water ripples.
constexpr const char* kDioramaWaterFrag = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uTime;
uniform float uAspect;
uniform float uHorizonY;
uniform float uBass;
uniform float uBeat;
uniform vec4 uRipples[6]; // x=rx (0..1), y=rz (0.15..1.0), z=age (<0 inactive), w=strength
uniform vec3 uAccent;
uniform vec3 uSecondary;
uniform vec3 uBg;
uniform float uDaylight;

void main() {
    vec2 uv = vec2(vUv.x, 1.0 - vUv.y);
    float dayMask = clamp(uDaylight, 0.0, 1.0);
    float isWater = step(uHorizonY, uv.y);

    // Sky gradient above horizon
    float skyU = clamp(uv.y / max(uHorizonY, 0.05), 0.0, 1.0);
    vec3 skyNight = mix(uBg * 0.55 + vec3(0.01, 0.015, 0.04), mix(uBg, uAccent * 0.42, 0.42), skyU * skyU);
    vec3 skyDay   = mix(vec3(0.88, 0.92, 0.98), vec3(0.96, 0.97, 0.99), skyU);
    vec3 skyCol = mix(skyNight, skyDay, dayMask);

    // Horizon atmospheric bloom band
    float horDist = abs(uv.y - uHorizonY);
    float horGlow = exp(-(horDist * horDist) / 0.0022) * (0.45 + uBass * 0.25 + uBeat * 0.20);
    vec3 horColor = mix(mix(uAccent, uSecondary, 0.35), uAccent, 0.5);

    // Perspective 3D water-mirror plane below horizon
    float waterDepth = clamp((uv.y - uHorizonY) / max(1.0 - uHorizonY, 0.05), 0.002, 1.0);
    float worldZ = 0.24 / (waterDepth + 0.035);
    float worldX = (uv.x - 0.5) * uAspect * worldZ;

    // Accumulate up to 6 concentric expanding beat ripples on the 3D water plane
    float rippleGlow = 0.0;
    float rippleWave = 0.0;
    for (int i = 0; i < 6; ++i) {
        float age = uRipples[i].z;
        float active = step(0.0, age) * (1.0 - step(2.2, age));
        float rCenterX = (uRipples[i].x - 0.5) * uAspect * 1.8;
        float rCenterZ = 0.35 + uRipples[i].y * 2.2;
        float distR = length(vec2(worldX - rCenterX, (worldZ - rCenterZ) * 0.85));
        float front = age * 1.45;
        float ringEnv = exp(-((distR - front) * (distR - front)) / (0.014 + age * 0.018));
        float fade = max(0.0, 1.0 - age / 2.2) * uRipples[i].w * active;
        rippleGlow += ringEnv * fade;
        rippleWave += sin((distR - front) * 26.0) * ringEnv * fade;
    }

    // Converging perspective water-mirror grid lines + subtle water wave shimmer
    float shimmer = sin(worldZ * 10.0 - uTime * 2.6 + sin(worldX * 4.0) * 0.8 + rippleWave * 4.5) * 0.04;
    float gx = abs(fract((worldX + shimmer) * 1.15 + 0.5) - 0.5);
    float gz = abs(fract((worldZ - uTime * 0.42) * 1.15 + 0.5) - 0.5);
    float gridLine = max(1.0 - smoothstep(0.0, 0.032, gx), 1.0 - smoothstep(0.0, 0.038, gz));
    float gridFade = smoothstep(0.02, 0.28, waterDepth) * (1.0 - smoothstep(0.65, 1.0, waterDepth));

    vec3 waterNight = mix(mix(uBg, uAccent * 0.36, 0.38), uBg * 0.40 + vec3(0.008, 0.012, 0.032), smoothstep(0.0, 0.85, waterDepth));
    vec3 waterDay   = mix(vec3(0.92, 0.94, 0.98), vec3(0.80, 0.86, 0.94), smoothstep(0.0, 0.90, waterDepth));
    vec3 waterCol = mix(waterNight, waterDay, dayMask);
    waterCol += horColor * (gridLine * gridFade * (0.20 + uBass * 0.14) + rippleGlow * (0.58 - dayMask * 0.24));
    waterCol += vec3(0.92, 0.96, 1.0) * max(0.0, rippleWave) * 0.22 * (1.0 - dayMask * 0.5);

    vec3 finalCol = mix(skyCol, waterCol, isWater);
    finalCol += horColor * horGlow * (1.0 - dayMask * 0.55);

    FragColor = vec4(clamp(finalCol, vec3(0.0), vec3(1.0)), 1.0);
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
        if (metaphorNvgImg_ > 0) nvgDeleteImage(vg, metaphorNvgImg_);
        if (postNvgImg_ > 0) nvgDeleteImage(vg, postNvgImg_);
    }
    lightNvgImg_ = 0;
    bloomNvgImg_ = 0;
    metaphorNvgImg_ = 0;
    postNvgImg_ = 0;

    if (lightFbo_) { glDeleteFramebuffers(1, &lightFbo_); lightFbo_ = 0; }
    if (lightTex_) { glDeleteTextures(1, &lightTex_); lightTex_ = 0; }
    if (metaphorFieldFbo_) { glDeleteFramebuffers(1, &metaphorFieldFbo_); metaphorFieldFbo_ = 0; }
    if (metaphorFieldTex_) { glDeleteTextures(1, &metaphorFieldTex_); metaphorFieldTex_ = 0; }
    if (metaphorDevFbo_)   { glDeleteFramebuffers(1, &metaphorDevFbo_);   metaphorDevFbo_ = 0; }
    if (metaphorDevTex_)   { glDeleteTextures(1, &metaphorDevTex_);       metaphorDevTex_ = 0; }
    if (postFbo_)          { glDeleteFramebuffers(1, &postFbo_);          postFbo_ = 0; }
    if (postTex_)          { glDeleteTextures(1, &postTex_);              postTex_ = 0; }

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

    if (lightProg_)         { glDeleteProgram(lightProg_);         lightProg_ = 0; }
    if (emitProg_)          { glDeleteProgram(emitProg_);          emitProg_ = 0; }
    if (downProg_)          { glDeleteProgram(downProg_);          downProg_ = 0; }
    if (upProg_)            { glDeleteProgram(upProg_);            upProg_ = 0; }
    if (metaphorFieldProg_) { glDeleteProgram(metaphorFieldProg_); metaphorFieldProg_ = 0; }
    if (metaphorDevProg_)   { glDeleteProgram(metaphorDevProg_);   metaphorDevProg_ = 0; }
    if (lensProg_)          { glDeleteProgram(lensProg_);          lensProg_ = 0; }
    if (glitchProg_)        { glDeleteProgram(glitchProg_);        glitchProg_ = 0; }
    if (diffProg_)          { glDeleteProgram(diffProg_);          diffProg_ = 0; }
    if (softFocusProg_)     { glDeleteProgram(softFocusProg_);     softFocusProg_ = 0; }
    if (nebbiaGlassProg_)   { glDeleteProgram(nebbiaGlassProg_);   nebbiaGlassProg_ = 0; }
    if (dioramaWaterProg_)  { glDeleteProgram(dioramaWaterProg_);  dioramaWaterProg_ = 0; }

    glReady_ = false;
}

bool StageGlEffects::ensureGlInitialized(NVGcontext* vg) {
    if (attemptedInit_) return glReady_;
    attemptedInit_ = true;

    lightProg_         = linkProgram(kQuadVert, kLumiereFrag);
    emitProg_          = linkProgram(kQuadVert, kBloomEmitFrag);
    downProg_          = linkProgram(kQuadVert, kKawaseDownFrag);
    upProg_            = linkProgram(kQuadVert, kKawaseUpFrag);
    metaphorFieldProg_ = linkProgram(kQuadVert, kMetaphorFieldFrag);
    metaphorDevProg_   = linkProgram(kQuadVert, kMetaphorDevelopFrag);
    lensProg_          = linkProgram(kQuadVert, kLensDistortFrag);
    glitchProg_        = linkProgram(kQuadVert, kGlitchTearFrag);
    diffProg_          = linkProgram(kQuadVert, kDifferenceFrag);
    softFocusProg_     = linkProgram(kQuadVert, kSoftFocusFrag);
    nebbiaGlassProg_   = linkProgram(kQuadVert, kNebbiaGlassFrag);
    dioramaWaterProg_  = linkProgram(kQuadVert, kDioramaWaterFrag);
    if (!lightProg_ || !emitProg_ || !downProg_ || !upProg_ ||
        !metaphorFieldProg_ || !metaphorDevProg_ ||
        !lensProg_ || !glitchProg_ || !diffProg_ || !softFocusProg_ ||
        !nebbiaGlassProg_ || !dioramaWaterProg_) {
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
    if (ok) ok = createRenderTarget(metaphorW_, metaphorH_, metaphorFieldFbo_, metaphorFieldTex_);
    if (ok) ok = createRenderTarget(metaphorW_, metaphorH_, metaphorDevFbo_, metaphorDevTex_);
    if (ok) ok = createRenderTarget(postW_, postH_, postFbo_, postTex_);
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
    metaphorNvgImg_ = nvglCreateImageFromHandleGL3(
        vg, metaphorDevTex_, metaphorW_, metaphorH_, NVG_IMAGE_FLIPY | NVG_IMAGE_NODELETE);
    postNvgImg_ = nvglCreateImageFromHandleGL3(
        vg, postTex_, postW_, postH_, NVG_IMAGE_FLIPY | NVG_IMAGE_NODELETE);

    glReady_ = (lightNvgImg_ > 0 && bloomNvgImg_ > 0 && metaphorNvgImg_ > 0 && postNvgImg_ > 0);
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

void StageGlEffects::renderMetaphorInkPass(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    const MetaphorFieldParams& params) {
    if (!vg || width <= 0.0f || height <= 0.0f || params.opacity <= 0.004f) return;

    if (!ensureGlInitialized(vg)) {
        renderMetaphorFallback(vg, x, y, width, height, params);
        return;
    }

    const int nShapes = std::clamp(params.shapeCount, 0, MetaphorFieldParams::kMaxShapes);
    GlStateBackup glBackup;
    glBackup.save();

    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(vao_);

    // Pass 1: Accumulate organic ink metaballs / rings / rules / waves into metaphorFieldFbo_
    glBindFramebuffer(GL_FRAMEBUFFER, metaphorFieldFbo_);
    glViewport(0, 0, metaphorW_, metaphorH_);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(metaphorFieldProg_);
    glUniform1f(glGetUniformLocation(metaphorFieldProg_, "uTime"), params.timeSec);
    glUniform1f(glGetUniformLocation(metaphorFieldProg_, "uAspect"), width / std::max(height, 1.0f));
    glUniform1f(glGetUniformLocation(metaphorFieldProg_, "uShapeCount"), static_cast<float>(nShapes));

    float posScale[MetaphorFieldParams::kMaxShapes * 4]{};
    float rotKindParam[MetaphorFieldParams::kMaxShapes * 4]{};
    float mixBuf[MetaphorFieldParams::kMaxShapes * 4]{};
    for (int i = 0; i < nShapes; ++i) {
        const auto& sh = params.shapes[static_cast<std::size_t>(i)];
        posScale[i * 4 + 0] = sh.x;
        posScale[i * 4 + 1] = sh.y;
        posScale[i * 4 + 2] = sh.sx;
        posScale[i * 4 + 3] = sh.sy;

        rotKindParam[i * 4 + 0] = std::cos(sh.rot);
        rotKindParam[i * 4 + 1] = std::sin(sh.rot);
        rotKindParam[i * 4 + 2] = sh.kind;
        rotKindParam[i * 4 + 3] = sh.param;

        mixBuf[i * 4 + 0] = sh.inkR;
        mixBuf[i * 4 + 1] = sh.toneG;
        mixBuf[i * 4 + 2] = sh.accentB;
        mixBuf[i * 4 + 3] = 0.0f;
    }
    glUniform4fv(glGetUniformLocation(metaphorFieldProg_, "uShapePosScale"), MetaphorFieldParams::kMaxShapes, posScale);
    glUniform4fv(glGetUniformLocation(metaphorFieldProg_, "uShapeRotKindParam"), MetaphorFieldParams::kMaxShapes, rotKindParam);
    glUniform4fv(glGetUniformLocation(metaphorFieldProg_, "uShapeMix"), MetaphorFieldParams::kMaxShapes, mixBuf);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    // Pass 2: Develop ink field with 8fps flow-warp, rotated halftone dots, sandpaper grain & crop marks
    glBindFramebuffer(GL_FRAMEBUFFER, metaphorDevFbo_);
    glViewport(0, 0, metaphorW_, metaphorH_);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(metaphorDevProg_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, metaphorFieldTex_);
    glUniform1i(glGetUniformLocation(metaphorDevProg_, "uField"), 0);
    glUniform2f(glGetUniformLocation(metaphorDevProg_, "uRes"),
                static_cast<float>(metaphorW_), static_cast<float>(metaphorH_));
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uTime"), params.timeSec);
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uFlow"), params.flow);
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uGrain"), params.grain);
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uDot"), params.dotSize);
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uAngle"), params.dotAngle);
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uFlood"), params.flood);
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uInvert"), params.invert);
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uSeed"), params.seed);
    glUniform1f(glGetUniformLocation(metaphorDevProg_, "uSeeThrough"), params.seeThrough);
    glUniform3f(glGetUniformLocation(metaphorDevProg_, "uPaper"), params.paperR, params.paperG, params.paperB);
    glUniform3f(glGetUniformLocation(metaphorDevProg_, "uInk"), params.inkR, params.inkG, params.inkB);
    glUniform3f(glGetUniformLocation(metaphorDevProg_, "uAccent"), params.accentR, params.accentG, params.accentB);
    glUniform3f(glGetUniformLocation(metaphorDevProg_, "uTone"), params.toneR, params.toneG, params.toneB);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    glBackup.restore();

    nvgSave(vg);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, metaphorNvgImg_, std::clamp(params.opacity, 0.0f, 1.0f)));
    nvgFill(vg);
    nvgRestore(vg);
}

void StageGlEffects::renderLensDistortionPass(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    unsigned int srcTexId,
    float distortion,
    float dispersion,
    float opacity) {
    if (!vg || !srcTexId || width <= 0.0f || height <= 0.0f || opacity <= 0.004f) return;
    if (!ensureGlInitialized(vg)) return;

    GlStateBackup glBackup;
    glBackup.save();

    glBindFramebuffer(GL_FRAMEBUFFER, postFbo_);
    glViewport(0, 0, postW_, postH_);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(lensProg_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(srcTexId));
    glUniform1i(glGetUniformLocation(lensProg_, "uSrcTex"), 0);
    glUniform1f(glGetUniformLocation(lensProg_, "uAspect"), width / std::max(height, 1.0f));
    glUniform1f(glGetUniformLocation(lensProg_, "uDistortion"), std::clamp(distortion, -2.0f, 2.0f));
    glUniform1f(glGetUniformLocation(lensProg_, "uDispersion"), std::clamp(dispersion, 0.0f, 2.0f));

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBackup.restore();

    nvgSave(vg);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, postNvgImg_, std::clamp(opacity, 0.0f, 1.0f)));
    nvgFill(vg);
    nvgRestore(vg);
}

void StageGlEffects::renderGlitchTearPass(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    unsigned int srcTexId,
    float amount,
    float seed,
    float opacity) {
    if (!vg || !srcTexId || width <= 0.0f || height <= 0.0f || amount <= 0.002f || opacity <= 0.004f) return;
    if (!ensureGlInitialized(vg)) return;

    GlStateBackup glBackup;
    glBackup.save();

    glBindFramebuffer(GL_FRAMEBUFFER, postFbo_);
    glViewport(0, 0, postW_, postH_);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(glitchProg_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(srcTexId));
    glUniform1i(glGetUniformLocation(glitchProg_, "uSrcTex"), 0);
    glUniform1f(glGetUniformLocation(glitchProg_, "uAmount"), std::clamp(amount, 0.0f, 1.5f));
    glUniform1f(glGetUniformLocation(glitchProg_, "uSeed"), seed);

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBackup.restore();

    nvgSave(vg);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, postNvgImg_, std::clamp(opacity, 0.0f, 1.0f)));
    nvgFill(vg);
    nvgRestore(vg);
}

void StageGlEffects::renderDifferenceInversionPass(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    unsigned int fgTexId,
    unsigned int bgTexId,
    const TemperaDifferenceParams& params) {
    if (!vg || !fgTexId || !bgTexId || width <= 0.0f || height <= 0.0f || params.opacity <= 0.004f) return;
    if (!ensureGlInitialized(vg)) return;

    const float inkLum = 0.2126f * params.inkR + 0.7152f * params.inkG + 0.0722f * params.inkB;
    const float paperLum = 0.2126f * params.paperR + 0.7152f * params.paperG + 0.0722f * params.paperB;

    GlStateBackup glBackup;
    glBackup.save();

    glBindFramebuffer(GL_FRAMEBUFFER, postFbo_);
    glViewport(0, 0, postW_, postH_);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(diffProg_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(fgTexId));
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bgTexId));
    glUniform1i(glGetUniformLocation(diffProg_, "uFgTex"), 0);
    glUniform1i(glGetUniformLocation(diffProg_, "uBgTex"), 1);
    glUniform2f(glGetUniformLocation(diffProg_, "uTexelSize"),
                1.0f / static_cast<float>(postW_), 1.0f / static_cast<float>(postH_));
    glUniform3f(glGetUniformLocation(diffProg_, "uInkColor"), params.inkR, params.inkG, params.inkB);
    glUniform3f(glGetUniformLocation(diffProg_, "uPaperColor"), params.paperR, params.paperG, params.paperB);
    glUniform1f(glGetUniformLocation(diffProg_, "uInkLum"), inkLum);
    glUniform1f(glGetUniformLocation(diffProg_, "uPaperLum"), paperLum);
    glUniform1f(glGetUniformLocation(diffProg_, "uBias"), std::clamp(params.threshold, 0.0f, 1.0f) - 0.5f);
    glUniform3f(glGetUniformLocation(diffProg_, "uTintA"), params.tintA[0], params.tintA[1], params.tintA[2]);
    glUniform3f(glGetUniformLocation(diffProg_, "uTintB"), params.tintB[0], params.tintB[1], params.tintB[2]);
    glUniform3f(glGetUniformLocation(diffProg_, "uTintC"), params.tintC[0], params.tintC[1], params.tintC[2]);
    glUniform3f(glGetUniformLocation(diffProg_, "uTintD"), params.tintD[0], params.tintD[1], params.tintD[2]);
    glUniform1f(glGetUniformLocation(diffProg_, "uTintAmount"), std::clamp(params.tintAmount, 0.0f, 1.0f));

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBackup.restore();

    nvgSave(vg);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, postNvgImg_, std::clamp(params.opacity, 0.0f, 1.0f)));
    nvgFill(vg);
    nvgRestore(vg);
}

void StageGlEffects::renderSoftFocusBlurPass(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    unsigned int srcTexId,
    float blurPx,
    float scale,
    float opacity) {
    if (!vg || !srcTexId || width <= 0.0f || height <= 0.0f || opacity <= 0.004f) return;
    if (!ensureGlInitialized(vg)) return;

    GlStateBackup glBackup;
    glBackup.save();

    glBindFramebuffer(GL_FRAMEBUFFER, postFbo_);
    glViewport(0, 0, postW_, postH_);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(softFocusProg_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(srcTexId));
    glUniform1i(glGetUniformLocation(softFocusProg_, "uSrcTex"), 0);
    glUniform2f(glGetUniformLocation(softFocusProg_, "uTexelSize"),
                1.0f / static_cast<float>(postW_), 1.0f / static_cast<float>(postH_));
    glUniform1f(glGetUniformLocation(softFocusProg_, "uBlurPx"), std::clamp(blurPx, 0.5f, 18.0f));
    glUniform1f(glGetUniformLocation(softFocusProg_, "uScale"), std::clamp(scale, 0.90f, 1.15f));

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBackup.restore();

    nvgSave(vg);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, postNvgImg_, std::clamp(opacity, 0.0f, 1.0f)));
    nvgFill(vg);
    nvgRestore(vg);
}

void StageGlEffects::renderNebbiaGlassPass(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    const NebbiaGlassParams& params) {
    if (!vg || width <= 0.0f || height <= 0.0f || params.opacity <= 0.004f) return;
    if (!ensureGlInitialized(vg)) return;

    GlStateBackup glBackup;
    glBackup.save();

    glBindFramebuffer(GL_FRAMEBUFFER, postFbo_);
    glViewport(0, 0, postW_, postH_);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(params.bgR, params.bgG, params.bgB, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(nebbiaGlassProg_);
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uTime"), params.timeSec);
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uAspect"), width / std::max(height, 1.0f));
    glUniform2f(glGetUniformLocation(nebbiaGlassProg_, "uSpot"), params.spotX, params.spotY);
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uWipe"), std::clamp(params.wipeProgress, 0.0f, 1.0f));
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uBreathFog"), std::clamp(params.breathFog, 0.0f, 1.0f));
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uRain"), std::clamp(params.rainStrength, 0.0f, 1.0f));
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uBeat"), std::clamp(params.beatImpact, 0.0f, 1.0f));
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uVocal"), std::clamp(params.vocalEnergy, 0.0f, 1.0f));
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uAquarium"), std::clamp(params.aquariumMode, 0.0f, 1.0f));
    glUniform3f(glGetUniformLocation(nebbiaGlassProg_, "uAccent"), params.accentR, params.accentG, params.accentB);
    glUniform3f(glGetUniformLocation(nebbiaGlassProg_, "uSecondary"), params.secR, params.secG, params.secB);
    glUniform3f(glGetUniformLocation(nebbiaGlassProg_, "uBg"), params.bgR, params.bgG, params.bgB);
    glUniform1f(glGetUniformLocation(nebbiaGlassProg_, "uDaylight"), params.isDaylight ? 1.0f : 0.0f);

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBackup.restore();

    nvgSave(vg);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, postNvgImg_, std::clamp(params.opacity, 0.0f, 1.0f)));
    nvgFill(vg);
    nvgRestore(vg);
}

void StageGlEffects::renderDioramaWaterPass(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    const DioramaWaterParams& params) {
    if (!vg || width <= 0.0f || height <= 0.0f || params.opacity <= 0.004f) return;
    if (!ensureGlInitialized(vg)) return;

    GlStateBackup glBackup;
    glBackup.save();

    glBindFramebuffer(GL_FRAMEBUFFER, postFbo_);
    glViewport(0, 0, postW_, postH_);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(params.bgR, params.bgG, params.bgB, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(dioramaWaterProg_);
    glUniform1f(glGetUniformLocation(dioramaWaterProg_, "uTime"), params.timeSec);
    glUniform1f(glGetUniformLocation(dioramaWaterProg_, "uAspect"), width / std::max(height, 1.0f));
    glUniform1f(glGetUniformLocation(dioramaWaterProg_, "uHorizonY"), std::clamp(params.horizonY, 0.35f, 0.78f));
    glUniform1f(glGetUniformLocation(dioramaWaterProg_, "uBass"), std::clamp(params.bassEnergy, 0.0f, 1.0f));
    glUniform1f(glGetUniformLocation(dioramaWaterProg_, "uBeat"), std::clamp(params.beatImpact, 0.0f, 1.0f));

    float ripBuf[DioramaWaterParams::kMaxRipples * 4]{};
    for (int i = 0; i < DioramaWaterParams::kMaxRipples; ++i) {
        ripBuf[i * 4 + 0] = params.rippleX[static_cast<std::size_t>(i)];
        ripBuf[i * 4 + 1] = params.rippleZ[static_cast<std::size_t>(i)];
        ripBuf[i * 4 + 2] = params.rippleAge[static_cast<std::size_t>(i)];
        ripBuf[i * 4 + 3] = params.rippleStrength[static_cast<std::size_t>(i)];
    }
    glUniform4fv(glGetUniformLocation(dioramaWaterProg_, "uRipples"), DioramaWaterParams::kMaxRipples, ripBuf);
    glUniform3f(glGetUniformLocation(dioramaWaterProg_, "uAccent"), params.accentR, params.accentG, params.accentB);
    glUniform3f(glGetUniformLocation(dioramaWaterProg_, "uSecondary"), params.secR, params.secG, params.secB);
    glUniform3f(glGetUniformLocation(dioramaWaterProg_, "uBg"), params.bgR, params.bgG, params.bgB);
    glUniform1f(glGetUniformLocation(dioramaWaterProg_, "uDaylight"), params.isDaylight ? 1.0f : 0.0f);

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBackup.restore();

    nvgSave(vg);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, postNvgImg_, std::clamp(params.opacity, 0.0f, 1.0f)));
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

void StageGlEffects::renderMetaphorFallback(
    NVGcontext* vg,
    float x,
    float y,
    float width,
    float height,
    const MetaphorFieldParams& params) {
    nvgSave(vg);
    const float inv = std::clamp(params.invert, 0.0f, 1.0f);
    const float pr = params.paperR + (params.inkR - params.paperR) * inv;
    const float pg = params.paperG + (params.inkG - params.paperG) * inv;
    const float pb = params.paperB + (params.inkB - params.paperB) * inv;
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillColor(vg, nvgRGBAf(pr, pg, pb, std::clamp(params.opacity, 0.0f, 1.0f)));
    nvgFill(vg);
    nvgRestore(vg);
}

} // namespace folia::app
