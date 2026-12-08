#include "folia/app/fluid_renderer.hpp"

#include <glad/glad.h>
#define NANOVG_GL3 1
#include <borealis/extern/nanovg/nanovg_gl.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace folia::app {
namespace {

constexpr int kSoraStarCount = 150;

constexpr const char* kFallbackVert = R"GLSL(
#version 330 core
layout (location = 0) in vec2 aPos;
out vec2 vUv;
void main() {
    vUv = aPos * 0.5 + 0.5;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";

// Embedded fallback kept 1:1 with resources/shaders/fluid_bg.frag (Maxwell-safe branchless single-exit)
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
uniform float uBeatImpact;
uniform float uBeatPhase;
uniform float uDimFactor;
uniform float uStyleMode;
uniform float uNomandEffect;
uniform float uDaylight;
uniform sampler2D uCoverTex;
uniform float uHasCover;
uniform sampler2D uCustomTex;
uniform float uHasCustom;
uniform float uCustomAspect;

void main() {
    vec2 uv = vUv;
    float aspect = uResolution.x / max(uResolution.y, 1.0);
    vec2 p = (uv - 0.5) * vec2(aspect, 1.0);
    float dist = length(p);

    float beatBoost = clamp(uBeatImpact, 0.0, 1.0);
    float phasePulse = 0.5 + 0.5 * cos(uBeatPhase * 6.2831853);
    float t = uTime * 0.24;
    float pulse = 1.0 + uBassEnergy * 0.22 + beatBoost * 0.16 + phasePulse * 0.04;

    float isCustom = step(4.5, uStyleMode);
    float isSora   = step(3.5, uStyleMode) * (1.0 - isCustom);
    float isNomand = step(2.5, uStyleMode) * (1.0 - step(3.5, uStyleMode));
    float isMonet  = step(1.5, uStyleMode) * (1.0 - step(2.5, uStyleMode));
    float isLatent = step(0.5, uStyleMode) * (1.0 - step(1.5, uStyleMode));
    float isCommon = 1.0 - step(0.5, uStyleMode);
    float dayMask  = clamp(uDaylight, 0.0, 1.0);
    float hasCov   = clamp(uHasCover, 0.0, 1.0);
    float hasCust  = clamp(uHasCustom, 0.0, 1.0);

    vec2 covDrift = vec2(sin(t * 0.31) * 0.045, cos(t * 0.27) * 0.045);
    float covScale = 0.82 + 0.05 * sin(t * 0.22);
    vec2 covUv = clamp((uv - 0.5) * covScale + 0.5 + covDrift, vec2(0.03), vec2(0.97));
    vec2 covFlipUv = vec2(covUv.x, 1.0 - covUv.y);
    float blurRad = 0.055 + 0.025 * isMonet;
    vec3 covSoft = texture(uCoverTex, covFlipUv).rgb * 0.28
                 + texture(uCoverTex, clamp(covFlipUv + vec2( blurRad,  blurRad), vec2(0.02), vec2(0.98))).rgb * 0.18
                 + texture(uCoverTex, clamp(covFlipUv + vec2(-blurRad,  blurRad), vec2(0.02), vec2(0.98))).rgb * 0.18
                 + texture(uCoverTex, clamp(covFlipUv + vec2( blurRad, -blurRad), vec2(0.02), vec2(0.98))).rgb * 0.18
                 + texture(uCoverTex, clamp(covFlipUv + vec2(-blurRad, -blurRad), vec2(0.02), vec2(0.98))).rgb * 0.18;

    vec2 c1 = vec2(-0.34,  0.19) + vec2(0.30, 0.22) * vec2(sin(t * 0.71 + 0.2), cos(t * 0.53 + 1.1));
    vec2 c2 = vec2( 0.35, -0.15) + vec2(0.28, 0.24) * vec2(sin(t * 0.59 + 2.4), cos(t * 0.83 + 0.5));
    vec2 c3 = vec2( 0.04,  0.29) + vec2(0.34, 0.18) * vec2(sin(t * 0.47 + 4.1), cos(t * 0.67 + 2.7));
    vec2 c4 = vec2(-0.18, -0.27) + vec2(0.30, 0.20) * vec2(sin(t * 0.63 + 1.6), cos(t * 0.41 + 3.8));
    vec2 warp = vec2(
        sin(p.y * 2.7 + t * 1.15) * 0.085 + cos(p.x * 2.0 - t * 0.75) * 0.06,
        cos(p.x * 2.5 - t * 0.95) * 0.085 + sin(p.y * 2.2 + t * 0.85) * 0.06
    );
    vec2 wp = p + warp * (1.0 + uMidEnergy * 0.35 + beatBoost * 0.22);
    float w1 = exp(-dot(wp - c1, wp - c1) * (2.1 / pulse));
    float w2 = exp(-dot(wp - c2, wp - c2) * (2.4 / pulse));
    float w3 = exp(-dot(wp - c3, wp - c3) * (2.9 / (1.0 + uMidEnergy * 0.25)));
    float w4 = exp(-dot(wp - c4, wp - c4) * 2.5);

    float latT = t + beatBoost * 0.18;
    vec2 latP = wp * 1.45 + vec2(sin(wp.y * 3.4 + latT * 1.6), cos(wp.x * 3.1 - latT * 1.3)) * 0.19;
    float latRibbon = 0.5 + 0.5 * sin(latP.x * 2.6 - latP.y * 2.1 + latT * 1.4);
    float latRibbon2 = 0.5 + 0.5 * cos(latP.x * 1.8 + latP.y * 3.2 - latT * 1.1);

    vec2 bc = mod(floor(gl_FragCoord.xy * 0.5), 4.0);
    vec2 bcLo = mod(bc, 2.0);
    vec2 bcHi = floor(bc * 0.5);
    float bayer01 = (mod(bcLo.x * 2.0 + bcLo.y * 3.0, 4.0) * 4.0 + mod(bcHi.x * 2.0 + bcHi.y * 3.0, 4.0) + 0.5) / 16.0;
    float bayerSigned = bayer01 - 0.5;

    float streakX = sin(uv.x * 260.0 + sin(uv.y * 12.0 + t) * 1.8) * 0.5 + 0.5;
    float streakFine = sin(uv.x * 540.0 + uv.y * 6.0) * 0.5 + 0.5;
    float monetStreaks = (streakX * 0.65 + streakFine * 0.35) - 0.5;
    float mist = 0.5 + 0.5 * sin(wp.x * 3.1 + wp.y * 2.4 + t * 0.8);

    float isNomLens   = step(3.5, uNomandEffect);
    float isNomHalf   = step(2.5, uNomandEffect) * (1.0 - isNomLens);
    float isNomPaper  = step(1.5, uNomandEffect) * (1.0 - step(2.5, uNomandEffect));
    float isNomDither = step(0.5, uNomandEffect) * (1.0 - step(1.5, uNomandEffect));
    float isNomFluted = 1.0 - step(0.5, uNomandEffect);

    float ribPhase = fract(uv.x * 34.0);
    float ribLens = sin((ribPhase - 0.5) * 6.2831853) * 0.020;
    float ribPeak = max(0.0, 1.0 - abs(ribPhase - 0.5) * 2.35);
    float ribSpec = (ribPeak * ribPeak * ribPeak) * 0.13;
    vec2 flutedUv = clamp(vec2(covFlipUv.x + ribLens, covFlipUv.y + sin(uv.y * 5.0 + t * 0.4) * 0.006), vec2(0.02), vec2(0.98));
    vec3 flutedSample = texture(uCoverTex, flutedUv).rgb * 0.65
                      + texture(uCoverTex, clamp(flutedUv + vec2(0.014, 0.0), vec2(0.02), vec2(0.98))).rgb * 0.35;

    vec2 pixUv = clamp(floor(covFlipUv * 96.0) / 96.0, vec2(0.02), vec2(0.98));
    vec3 ditherQuant = clamp(floor(texture(uCoverTex, pixUv).rgb * 4.0 + bayer01) / 4.0, vec3(0.0), vec3(1.0));

    float fibA = fract(sin(dot(floor(gl_FragCoord.xy * vec2(0.55, 2.4)), vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
    float fibB = fract(sin(dot(floor(gl_FragCoord.xy * vec2(2.2, 0.5)), vec2(39.346, 11.135))) * 43758.5453) - 0.5;
    float paperRelief = fibA * 0.075 + fibB * 0.045 + sin(wp.x * 7.5 + sin(wp.y * 5.2)) * 0.06;

    vec2 hg = gl_FragCoord.xy / 7.0;
    float rowOdd = mod(floor(hg.y / 0.8660254), 2.0);
    vec2 hexCell = vec2(fract(hg.x + rowOdd * 0.5) - 0.5, fract(hg.y / 0.8660254) - 0.5);
    float hexDist = length(vec2(hexCell.x, hexCell.y * 0.8660254));
    float htLum = dot(covSoft, vec3(0.2126, 0.7152, 0.0722));
    float htRad = sqrt(clamp(htLum * 0.92 + 0.08, 0.0, 1.0)) * 0.44;
    float htDot = 1.0 - smoothstep(htRad - 0.08, htRad + 0.08, hexDist);

    vec2 lCent = (uv - 0.5) * vec2(aspect, 1.0);
    float lR2 = dot(lCent, lCent);
    float lScale = 1.0 - 0.34 * lR2 + 0.055 * lR2 * lR2;
    vec2 lUv = vec2((lCent.x * lScale) / aspect + 0.5, 1.0 - (lCent.y * lScale + 0.5));
    float lR = sqrt(max(lR2, 1e-5));
    vec2 lDisp = vec2((lCent.x / lR) / aspect, -(lCent.y / lR)) * (0.016 * smoothstep(0.10, 0.88, lR));
    vec3 lensCov = vec3(
        texture(uCoverTex, clamp(lUv + lDisp, vec2(0.02), vec2(0.98))).r,
        texture(uCoverTex, clamp(lUv,         vec2(0.02), vec2(0.98))).g,
        texture(uCoverTex, clamp(lUv - lDisp, vec2(0.02), vec2(0.98))).b
    );

    float skyGrad = smoothstep(-0.55, 0.55, p.y);
    float nebTerm = p.y + 0.10 - sin(p.x * 1.9 + t * 0.5) * 0.15;
    float nebula = exp(-(nebTerm * nebTerm) * 4.8);
    float nebTerm2 = p.y - 0.22 + cos(p.x * 1.4 - t * 0.35) * 0.16;
    float nebula2 = exp(-(nebTerm2 * nebTerm2) * 6.2);

    float custAspect = max(uCustomAspect, 0.25);
    vec2 fitScale = vec2(min(1.0, aspect / custAspect), min(1.0, custAspect / aspect));
    float kbZoom = 0.96 - 0.025 * sin(t * 0.19);
    vec2 custUv = (uv - 0.5) * fitScale * kbZoom + 0.5 + vec2(sin(t * 0.14), cos(t * 0.11)) * 0.015;
    vec3 custSample = texture(uCustomTex, clamp(vec2(custUv.x, 1.0 - custUv.y), vec2(0.005), vec2(0.995))).rgb;
    float readGrad = mix(0.84, 0.62, clamp(1.0 - uv.y, 0.0, 1.0));

    vec2 hp = fract((gl_FragCoord.xy + fract(uTime) * 19.0) * vec2(123.34, 456.21));
    hp += dot(hp, hp + 45.32);
    float grainRaw = fract(hp.x * hp.y) - 0.5;

    vec3 meshNight = uColor0 * 0.72;
    meshNight = mix(meshNight, uColor1, clamp(w1 * 0.85, 0.0, 1.0));
    meshNight = mix(meshNight, uColor2, clamp(w2 * 0.78, 0.0, 1.0));
    meshNight += uColor3 * (w3 * 0.36 + w4 * 0.16) * (0.85 + uBassEnergy * 0.38 + beatBoost * 0.22);

    vec3 commonNight = mix(meshNight, covSoft * 0.72 + meshNight * 0.32, 0.62 * hasCov);
    vec3 latentNight = mix(uColor0 * 0.52, uColor1 * 0.94, latRibbon * 0.76);
    latentNight = mix(latentNight, uColor2 * 0.96, latRibbon2 * 0.60);
    latentNight += uColor3 * (0.14 + beatBoost * 0.20 + phasePulse * 0.05) * latRibbon * latRibbon2 + bayerSigned * 0.048;
    vec3 monetNight = mix(mix(meshNight, mix(covSoft, uColor1, 0.26) * 0.82, 0.78 * hasCov), mix(uColor1, uColor3, 0.52), mist * 0.20) + vec3(monetStreaks * 0.038);

    vec3 nomFlutedN = mix(meshNight * 0.90, flutedSample * 0.82, 0.84 * hasCov) + vec3(ribSpec) * mix(vec3(1.0), uColor3, 0.45);
    vec3 nomDitherN = mix(clamp(floor(meshNight * 4.0 + bayer01) / 4.0, vec3(0.0), vec3(1.0)), mix(ditherQuant * 0.82, uColor3 * (0.35 + 0.55 * bayer01), 0.16), 0.84 * hasCov);
    vec3 nomPaperN  = mix(meshNight * 0.88, covSoft * 0.78, 0.80 * hasCov) + vec3(paperRelief) * mix(vec3(0.85), uColor3, 0.30);
    vec3 nomHalfN   = mix(uColor0 * 0.42, mix(uColor2, mix(covSoft, uColor3, 0.35), 0.75 * hasCov), htDot * 0.92) + vec3(grainRaw * 0.025);
    vec3 nomLensN   = mix(meshNight * 0.92, lensCov * 0.84, 0.86 * hasCov) + uColor3 * (lR2 * 0.09);
    vec3 nomandNight = nomFlutedN * isNomFluted + nomDitherN * isNomDither + nomPaperN * isNomPaper + nomHalfN * isNomHalf + nomLensN * isNomLens;

    vec3 deepSky = mix(uColor0 * 0.34 + vec3(0.010, 0.016, 0.048), uColor1 * 0.38 + vec3(0.018, 0.028, 0.075), skyGrad);
    vec3 soraNight = mix(meshNight * 0.22, deepSky, 0.82) + uColor3 * nebula * (0.14 + uMidEnergy * 0.14 + beatBoost * 0.08) + uColor2 * nebula2 * (0.09 + uBassEnergy * 0.08);
    vec3 customNight = mix(mix(meshNight, covSoft * 0.82, 0.75 * hasCov), custSample, hasCust) * readGrad;

    vec3 nightCol = commonNight * isCommon + latentNight * isLatent + monetNight * isMonet + nomandNight * isNomand + soraNight * isSora + customNight * isCustom;
    nightCol = nightCol * mix(0.60, 1.0, 1.0 - smoothstep(0.45, 1.28, dist)) + grainRaw * 0.018;
    nightCol *= mix(uDimFactor, max(uDimFactor, 0.86), isCustom * hasCust);
    nightCol = nightCol / (1.0 + nightCol * 0.30);

    vec3 paperBase = mix(vec3(0.945, 0.955, 0.975), clamp(uColor0, vec3(0.86), vec3(0.98)), 0.45);
    vec3 pastel1 = mix(vec3(0.92, 0.94, 0.98), uColor1, 0.44);
    vec3 pastel2 = mix(vec3(0.94, 0.92, 0.98), uColor2, 0.40);
    vec3 pastel3 = mix(vec3(0.98, 0.95, 0.91), uColor3, 0.36);
    vec3 meshDay = mix(mix(paperBase, pastel1, clamp(w1 * 0.56, 0.0, 0.56)), pastel2, clamp(w2 * 0.50, 0.0, 0.50));
    meshDay = mix(meshDay, pastel3, clamp((w3 * 0.38 + w4 * 0.18) * (0.9 + uBassEnergy * 0.2), 0.0, 0.42));

    vec3 covPastel = mix(vec3(0.94, 0.95, 0.98), covSoft, 0.36);
    vec3 commonDay = mix(meshDay, covPastel, 0.55 * hasCov);
    vec3 latentDay = mix(mix(paperBase, pastel1, latRibbon * 0.56), pastel2, latRibbon2 * 0.44) + bayerSigned * 0.028;
    vec3 monetDay  = mix(meshDay, covPastel, 0.68 * hasCov) + vec3(monetStreaks * 0.024);
    vec3 nomFlutedD = mix(meshDay, mix(vec3(0.92, 0.94, 0.97), flutedSample, 0.44), 0.74 * hasCov) + vec3(ribSpec * 0.65);
    vec3 nomDitherD = mix(paperBase, mix(vec3(0.90, 0.92, 0.96), ditherQuant, 0.48), 0.72 * hasCov) + bayerSigned * 0.042;
    vec3 nomPaperD  = mix(paperBase, covPastel, 0.62 * hasCov) + vec3(paperRelief * 0.68);
    vec3 nomHalfD   = mix(paperBase, mix(pastel1, pastel2, 0.5), (1.0 - htDot) * 0.38);
    vec3 nomLensD   = mix(meshDay, mix(vec3(0.92, 0.93, 0.97), lensCov, 0.48), 0.76 * hasCov);
    vec3 nomandDay  = nomFlutedD * isNomFluted + nomDitherD * isNomDither + nomPaperD * isNomPaper + nomHalfD * isNomHalf + nomLensD * isNomLens;
    vec3 soraDay   = mix(vec3(0.84, 0.91, 0.99), vec3(0.96, 0.97, 0.99), skyGrad) + pastel3 * nebula * 0.18;
    vec3 customDay = mix(mix(meshDay, covPastel, 0.65 * hasCov), mix(custSample, vec3(0.97, 0.98, 1.0), 0.24), hasCust);

    vec3 dayCol = commonDay * isCommon + latentDay * isLatent + monetDay * isMonet + nomandDay * isNomand + soraDay * isSora + customDay * isCustom;
    dayCol = dayCol * mix(0.945, 1.0, 1.0 - smoothstep(0.55, 1.35, dist)) + grainRaw * 0.011;

    vec3 finalCol = mix(nightCol, dayCol, dayMask);
    FragColor = vec4(clamp(finalCol, vec3(0.0), vec3(1.0)), 1.0);
}
)GLSL";

// Direct Maxwell-safe port of upstream backgrounds/sora/SoraBackground.tsx (150 independent GPU stars).
// Uses triangle-quad sprites instead of GL_POINTS so point-size caps never clip bright stars on Switch.
constexpr const char* kSoraStarVert = R"GLSL(
#version 330 core
layout (location = 0) in vec3 aStar; // x=starIndex, y=cornerX (-1..1), z=cornerY (-1..1)

uniform vec2 uResolution;
uniform float uTime;
uniform float uBeatImpact;

out vec2 vLocal;
out float vBlink;
out float vAccentMask;

void main() {
    float seed = aStar.x * 123.456;
    float speedRand = fract(sin(dot(vec2(seed, 1.1), vec2(127.1, 311.7))) * 43758.5453);
    float sizeRand  = fract(sin(dot(vec2(seed, 2.2), vec2(127.1, 311.7))) * 43758.5453);
    float yRand     = fract(sin(dot(vec2(seed, 3.3), vec2(127.1, 311.7))) * 43758.5453);
    float xRand     = fract(sin(dot(vec2(seed, 4.4), vec2(127.1, 311.7))) * 43758.5453);
    float blinkRand = fract(sin(dot(vec2(seed, 5.5), vec2(127.1, 311.7))) * 43758.5453);
    float colorRand = fract(sin(dot(vec2(seed, 6.6), vec2(127.1, 311.7))) * 43758.5453);

    float aspect = uResolution.x / max(uResolution.y, 1.0);
    float speed = 0.008 + speedRand * 0.024;
    float s2 = sizeRand * sizeRand;
    float size = 0.0022 + 0.0105 * (s2 * s2); // exact upstream size_rand^3.8 feel without pow()

    float y = -0.45 + yRand * 0.90;
    float margin = 0.05;
    float spanW = aspect + margin * 2.0;
    float x = fract(xRand + uTime * speed) * spanW - (aspect * 0.5 + margin);
    float wave = sin(uTime * 0.30 + yRand * 6.2831853) * 0.006;

    float halfNdcY = max(2.2 / max(uResolution.y, 1.0), size * 2.4) * (1.0 + uBeatImpact * 0.18);
    float halfNdcX = halfNdcY / max(aspect, 0.5);

    vec2 centerNdc = vec2(x / (aspect * 0.5), (y + wave) / 0.5);
    vec2 posNdc = centerNdc + aStar.yz * vec2(halfNdcX, halfNdcY);
    gl_Position = vec4(posNdc, 0.0, 1.0);

    vLocal = aStar.yz;
    vBlink = 0.30 + 0.70 * (0.5 + 0.5 * sin(uTime * (1.0 + blinkRand * 2.5) + xRand * 6.2831853));
    vAccentMask = step(0.90, colorRand);
}
)GLSL";

constexpr const char* kSoraStarFrag = R"GLSL(
#version 330 core
in vec2 vLocal;
in float vBlink;
in float vAccentMask;
out vec4 FragColor;

uniform vec3 uStarColor;
uniform vec3 uStarAccent;
uniform float uStarAlpha;

void main() {
    float dist = length(vLocal);
    float core = smoothstep(0.95, 0.15, dist);
    float alpha = clamp(core * vBlink * uStarAlpha, 0.0, 1.0);
    vec3 col = mix(uStarColor, uStarAccent, vAccentMask);
    FragColor = vec4(col * alpha, alpha);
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

GLuint linkProgram(const std::string& vsSrc, const std::string& fsSrc) {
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
    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

bool createBgTarget(int w, int h, unsigned int& outFbo, unsigned int& outTex) {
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

float smoothstep01(float a, float b, float x) {
    if (std::abs(b - a) < 1e-6f) return (x >= b) ? 1.0f : 0.0f;
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

FluidBackgroundRenderer::~FluidBackgroundRenderer() {
    destroy(nullptr);
}

void FluidBackgroundRenderer::destroy(NVGcontext* vg) {
    if (vg) {
        if (nvgImageHandle_ > 0) nvgDeleteImage(vg, nvgImageHandle_);
        if (prevNvgImageHandle_ > 0) nvgDeleteImage(vg, prevNvgImageHandle_);
    }
    nvgImageHandle_ = 0;
    prevNvgImageHandle_ = 0;

    if (fbo_)          { glDeleteFramebuffers(1, &fbo_);      fbo_ = 0; }
    if (colorTex_)     { glDeleteTextures(1, &colorTex_);     colorTex_ = 0; }
    if (prevFbo_)      { glDeleteFramebuffers(1, &prevFbo_);  prevFbo_ = 0; }
    if (prevColorTex_) { glDeleteTextures(1, &prevColorTex_); prevColorTex_ = 0; }
    if (coverTex_)     { glDeleteTextures(1, &coverTex_);     coverTex_ = 0; }
    if (customTex_)    { glDeleteTextures(1, &customTex_);    customTex_ = 0; }
    uploadedCoverRev_ = 0;
    hasCoverTex_ = false;
    uploadedCustomRev_ = 0;
    hasCustomTex_ = false;

    if (vbo_)          { glDeleteBuffers(1, &vbo_);           vbo_ = 0; }
    if (vao_)          { glDeleteVertexArrays(1, &vao_);      vao_ = 0; }
    if (soraVbo_)      { glDeleteBuffers(1, &soraVbo_);       soraVbo_ = 0; }
    if (soraVao_)      { glDeleteVertexArrays(1, &soraVao_);  soraVao_ = 0; }
    if (program_)      { glDeleteProgram(program_);           program_ = 0; }
    if (soraStarProg_) { glDeleteProgram(soraStarProg_);      soraStarProg_ = 0; }
    glReady_ = false;
}

bool FluidBackgroundRenderer::ensureGlInitialized(NVGcontext* vg) {
    if (attemptedInit_) return glReady_;
    attemptedInit_ = true;

    std::string vsSrc = loadShaderText("romfs:/shaders/fluid_bg.vert", kFallbackVert);
    std::string fsSrc = loadShaderText("romfs:/shaders/fluid_bg.frag", kFallbackFrag);
    program_ = linkProgram(vsSrc, fsSrc);
    if (!program_) {
        program_ = linkProgram(kFallbackVert, kFallbackFrag);
    }
    soraStarProg_ = linkProgram(kSoraStarVert, kSoraStarFrag);
    if (!program_) {
        destroy(vg);
        return false;
    }

    GLint prevVao = 0, prevFbo = 0, prevTex = 0, prevBuf = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuf);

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

    // Pre-bake 150 independent Sora star sprite quads (6 vertices * 3 floats each)
    std::vector<float> starVerts;
    starVerts.reserve(static_cast<std::size_t>(kSoraStarCount) * 6 * 3);
    static constexpr float kCorners[6][2] = {
        {-1.0f, -1.0f}, { 1.0f, -1.0f}, { 1.0f,  1.0f},
        {-1.0f, -1.0f}, { 1.0f,  1.0f}, {-1.0f,  1.0f},
    };
    for (int i = 0; i < kSoraStarCount; ++i) {
        const float idx = static_cast<float>(i);
        for (int c = 0; c < 6; ++c) {
            starVerts.push_back(idx);
            starVerts.push_back(kCorners[c][0]);
            starVerts.push_back(kCorners[c][1]);
        }
    }
    glGenVertexArrays(1, &soraVao_);
    glGenBuffers(1, &soraVbo_);
    glBindVertexArray(soraVao_);
    glBindBuffer(GL_ARRAY_BUFFER, soraVbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(starVerts.size() * sizeof(float)), starVerts.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);

    bool complete = createBgTarget(texW_, texH_, fbo_, colorTex_);
    complete = complete && createBgTarget(texW_, texH_, prevFbo_, prevColorTex_);

    // Cover (GL_TEXTURE1) and Custom wallpaper (GL_TEXTURE2) textures
    static const std::uint8_t kFallbackPix[4] = {24, 30, 48, 255};
    auto initPlaceholder = [&](unsigned int& tex) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, kFallbackPix);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    initPlaceholder(coverTex_);
    initPlaceholder(customTex_);

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevBuf));
    glBindVertexArray(static_cast<GLuint>(prevVao));

    if (!complete) {
        destroy(vg);
        return false;
    }

    nvgImageHandle_ = nvglCreateImageFromHandleGL3(vg, colorTex_, texW_, texH_, NVG_IMAGE_FLIPY | NVG_IMAGE_NODELETE);
    prevNvgImageHandle_ = nvglCreateImageFromHandleGL3(vg, prevColorTex_, texW_, texH_, NVG_IMAGE_FLIPY | NVG_IMAGE_NODELETE);
    glReady_ = (nvgImageHandle_ > 0 && prevNvgImageHandle_ > 0);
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

void FluidBackgroundRenderer::uploadCustomIfChanged(const std::uint8_t* customRgba, int customW, int customH, std::uint64_t customRev) {
    if (!customTex_) return;
    if (!customRgba || customW <= 0 || customH <= 0 || customRev == 0) {
        hasCustomTex_ = false;
        return;
    }
    if (customRev == uploadedCustomRev_ && hasCustomTex_) return;
    GLint prevTex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glBindTexture(GL_TEXTURE_2D, customTex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, customW, customH, 0, GL_RGBA, GL_UNSIGNED_BYTE, customRgba);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
    uploadedCustomRev_ = customRev;
    customAspect_ = static_cast<float>(customW) / static_cast<float>(std::max(1, customH));
    hasCustomTex_ = true;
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
    std::uint64_t coverRev,
    NomandEffect nomandEffect,
    const std::uint8_t* customRgba,
    int customW,
    int customH,
    std::uint64_t customRev,
    float dtSec) {
    if (!vg || width <= 0.0f || height <= 0.0f) return;

    if (!ensureGlInitialized(vg)) {
        renderNanoVgFallback(vg, x, y, width, height, timeSec, palette, bands, dimFactor);
        return;
    }

    uploadCoverIfChanged(coverRgba64, coverRev);
    uploadCustomIfChanged(customRgba, customW, customH, customRev);

    // Zero-copy ping-pong FBO swap on BackgroundStyle or NomandEffect switch for smooth softFocus dissolve
    const float dt = std::clamp(dtSec, 0.001f, 0.06f);
    if (!styleInit_) {
        lastStyle_ = style;
        lastNomand_ = nomandEffect;
        bgTrans_ = 1.0f;
        styleInit_ = true;
    } else if (style != lastStyle_ || (style == BackgroundStyle::Nomand && nomandEffect != lastNomand_)) {
        std::swap(fbo_, prevFbo_);
        std::swap(colorTex_, prevColorTex_);
        std::swap(nvgImageHandle_, prevNvgImageHandle_);
        lastStyle_ = style;
        lastNomand_ = nomandEffect;
        bgTrans_ = 0.0f;
    }
    if (bgTrans_ < 1.0f) {
        bgTrans_ = std::min(1.0f, bgTrans_ + dt / 0.48f);
    }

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
    GLint prevBlendSrcRgb = GL_ONE, prevBlendDstRgb = GL_ZERO, prevBlendSrcA = GL_ONE, prevBlendDstA = GL_ZERO;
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
    glGetIntegerv(GL_BLEND_SRC_RGB, &prevBlendSrcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &prevBlendDstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prevBlendSrcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prevBlendDstA);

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
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, customTex_);
    glUniform1i(glGetUniformLocation(program_, "uCoverTex"), 1);
    glUniform1f(glGetUniformLocation(program_, "uHasCover"), hasCoverTex_ ? 1.0f : 0.0f);
    glUniform1i(glGetUniformLocation(program_, "uCustomTex"), 2);
    glUniform1f(glGetUniformLocation(program_, "uHasCustom"), hasCustomTex_ ? 1.0f : 0.0f);
    glUniform1f(glGetUniformLocation(program_, "uCustomAspect"), customAspect_);
    glUniform1f(glGetUniformLocation(program_, "uTime"), timeSec);
    glUniform2f(glGetUniformLocation(program_, "uResolution"), static_cast<float>(texW_), static_cast<float>(texH_));
    glUniform3f(glGetUniformLocation(program_, "uColor0"), palette.backdrop.r, palette.backdrop.g, palette.backdrop.b);
    glUniform3f(glGetUniformLocation(program_, "uColor1"), palette.orbPrimary.r, palette.orbPrimary.g, palette.orbPrimary.b);
    glUniform3f(glGetUniformLocation(program_, "uColor2"), palette.orbSecondary.r, palette.orbSecondary.g, palette.orbSecondary.b);
    glUniform3f(glGetUniformLocation(program_, "uColor3"), palette.orbHighlight.r, palette.orbHighlight.g, palette.orbHighlight.b);
    glUniform1f(glGetUniformLocation(program_, "uBassEnergy"), bands.bass);
    glUniform1f(glGetUniformLocation(program_, "uMidEnergy"), bands.mid);
    glUniform1f(glGetUniformLocation(program_, "uBeatImpact"), bands.beatImpact);
    glUniform1f(glGetUniformLocation(program_, "uBeatPhase"), bands.beatPhase);
    glUniform1f(glGetUniformLocation(program_, "uDimFactor"), dimFactor);

    float styleCode = 0.0f;
    if (style == BackgroundStyle::Latent)      styleCode = 1.0f;
    else if (style == BackgroundStyle::Monet)  styleCode = 2.0f;
    else if (style == BackgroundStyle::Nomand) styleCode = 3.0f;
    else if (style == BackgroundStyle::Sora)   styleCode = 4.0f;
    else if (style == BackgroundStyle::Custom) styleCode = 5.0f;
    glUniform1f(glGetUniformLocation(program_, "uStyleMode"), styleCode);
    glUniform1f(glGetUniformLocation(program_, "uNomandEffect"), static_cast<float>(static_cast<int>(nomandEffect)));
    glUniform1f(glGetUniformLocation(program_, "uDaylight"), palette.isDaylight ? 1.0f : 0.0f);

    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    // Pass 2 for Sora: 150 independent GPU drifting & twinkling star sprites (exact SoraBackground.tsx)
    if (style == BackgroundStyle::Sora && soraStarProg_ && soraVao_) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(soraStarProg_);
        glUniform2f(glGetUniformLocation(soraStarProg_, "uResolution"), static_cast<float>(texW_), static_cast<float>(texH_));
        glUniform1f(glGetUniformLocation(soraStarProg_, "uTime"), timeSec);
        glUniform1f(glGetUniformLocation(soraStarProg_, "uBeatImpact"), bands.beatImpact);
        if (palette.isDaylight) {
            glUniform3f(glGetUniformLocation(soraStarProg_, "uStarColor"), 0.25f, 0.38f, 0.62f);
            glUniform3f(glGetUniformLocation(soraStarProg_, "uStarAccent"), palette.accent.r, palette.accent.g, palette.accent.b);
            glUniform1f(glGetUniformLocation(soraStarProg_, "uStarAlpha"), 0.42f);
        } else {
            glUniform3f(glGetUniformLocation(soraStarProg_, "uStarColor"), 0.94f, 0.97f, 1.0f);
            glUniform3f(glGetUniformLocation(soraStarProg_, "uStarAccent"), palette.accent.r, palette.accent.g, palette.accent.b);
            glUniform1f(glGetUniformLocation(soraStarProg_, "uStarAlpha"), 0.92f * std::max(0.55f, dimFactor));
        }
        glBindVertexArray(soraVao_);
        glDrawArrays(GL_TRIANGLES, 0, kSoraStarCount * 6);
        glDisable(GL_BLEND);
    }

    // Restore GL state completely before NanoVG paints the quad
    glBlendFuncSeparate(
        static_cast<GLenum>(prevBlendSrcRgb), static_cast<GLenum>(prevBlendDstRgb),
        static_cast<GLenum>(prevBlendSrcA),   static_cast<GLenum>(prevBlendDstA));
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

    // Opaque base backdrop first, then composite FBO(s) with smooth softFocus transition
    nvgBeginPath(vg);
    nvgRect(vg, x, y, width, height);
    nvgFillColor(vg, nvgRGBf(bgR, bgG, bgB));
    nvgFill(vg);

    if (bgTrans_ < 0.995f && prevNvgImageHandle_ > 0) {
        const float easeT = smoothstep01(0.0f, 1.0f, bgTrans_);
        const float outScale = 1.0f + easeT * 0.022f;
        const float inScale = 1.022f - easeT * 0.022f;

        nvgSave(vg);
        nvgTranslate(vg, x + width * 0.5f, y + height * 0.5f);
        nvgScale(vg, outScale, outScale);
        nvgTranslate(vg, -(x + width * 0.5f), -(y + height * 0.5f));
        nvgBeginPath(vg);
        nvgRect(vg, x, y, width, height);
        nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, prevNvgImageHandle_, 1.0f - easeT));
        nvgFill(vg);
        nvgRestore(vg);

        nvgSave(vg);
        nvgTranslate(vg, x + width * 0.5f, y + height * 0.5f);
        nvgScale(vg, inScale, inScale);
        nvgTranslate(vg, -(x + width * 0.5f), -(y + height * 0.5f));
        nvgBeginPath(vg);
        nvgRect(vg, x, y, width, height);
        nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, nvgImageHandle_, easeT));
        nvgFill(vg);
        nvgRestore(vg);
    } else {
        nvgBeginPath(vg);
        nvgRect(vg, x, y, width, height);
        nvgFillPaint(vg, nvgImagePattern(vg, x, y, width, height, 0.0f, nvgImageHandle_, 1.0f));
        nvgFill(vg);
    }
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
