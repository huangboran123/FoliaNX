#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uTime;
uniform vec2 uResolution;
uniform vec3 uColor0;        // Deep backdrop base
uniform vec3 uColor1;        // Primary cover orb
uniform vec3 uColor2;        // Secondary accent orb
uniform vec3 uColor3;        // Highlight luminance orb
uniform float uBassEnergy;   // [0..1] smoothed low-frequency pulse
uniform float uMidEnergy;    // [0..1] smoothed vocal/mid energy
uniform float uBeatImpact;   // [0..1] real-time beat punch envelope
uniform float uBeatPhase;    // [0..1) phase-locked musical quarter-note clock
uniform float uDimFactor;    // [0..1] dimness for home/dark mode
uniform float uStyleMode;    // 0: Common, 1: Latent, 2: Monet, 3: Nomand, 4: Sora, 5: Custom
uniform float uNomandEffect; // 0: FlutedGlass, 1: Dithering, 2: PaperTexture, 3: HalftoneDots, 4: LensDistortion
uniform float uDaylight;     // 0: Night, 1: Daylight porcelain silk
uniform sampler2D uCoverTex; // 64x64 real album cover texture
uniform float uHasCover;     // 1.0 when real cover texture is uploaded
uniform sampler2D uCustomTex;// Custom SD/URL wallpaper texture
uniform float uHasCustom;    // 1.0 when custom wallpaper texture is uploaded
uniform float uCustomAspect; // customW / customH for exact object-fit: cover

void main() {
    // Strictly branchless single-exit main() with zero early returns, pow(), discard, or subroutines:
    // Maxwell (Tegra X1) + Switch emulators 100% safe & ultra-fast.
    vec2 uv = vUv;
    float aspect = uResolution.x / max(uResolution.y, 1.0);
    vec2 p = (uv - 0.5) * vec2(aspect, 1.0);
    float dist = length(p);

    float beatBoost = clamp(uBeatImpact, 0.0, 1.0);
    float phasePulse = 0.5 + 0.5 * cos(uBeatPhase * 6.2831853);
    float t = uTime * 0.24;
    float pulse = 1.0 + uBassEnergy * 0.22 + beatBoost * 0.16 + phasePulse * 0.04;

    // Style masks: 0=Common, 1=Latent, 2=Monet, 3=Nomand, 4=Sora, 5=Custom
    float isCustom = step(4.5, uStyleMode);
    float isSora   = step(3.5, uStyleMode) * (1.0 - isCustom);
    float isNomand = step(2.5, uStyleMode) * (1.0 - step(3.5, uStyleMode));
    float isMonet  = step(1.5, uStyleMode) * (1.0 - step(2.5, uStyleMode));
    float isLatent = step(0.5, uStyleMode) * (1.0 - step(1.5, uStyleMode));
    float isCommon = 1.0 - step(0.5, uStyleMode);
    float dayMask  = clamp(uDaylight, 0.0, 1.0);
    float hasCov   = clamp(uHasCover, 0.0, 1.0);
    float hasCust  = clamp(uHasCustom, 0.0, 1.0);

    // 1. Real soft-focus blurred album cover sample (5-tap wide disc blur for Common & Monet)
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

    // 2. Organic drifting mesh orbs (base for Common + Latent MeshGradient)
    vec2 c1 = vec2(-0.34,  0.19) + vec2(0.30, 0.22) * vec2(sin(t * 0.71 + 0.2), cos(t * 0.53 + 1.1));
    vec2 c2 = vec2( 0.35, -0.15) + vec2(0.28, 0.24) * vec2(sin(t * 0.59 + 2.4), cos(t * 0.83 + 0.5));
    vec2 c3 = vec2( 0.04,  0.29) + vec2(0.34, 0.18) * vec2(sin(t * 0.47 + 4.1), cos(t * 0.67 + 2.7));
    vec2 c4 = vec2(-0.18, -0.27) + vec2(0.30, 0.20) * vec2(sin(t * 0.63 + 1.6), cos(t * 0.41 + 3.8));

    vec2 warp = vec2(
        sin(p.y * 2.7 + t * 1.15) * 0.085 + cos(p.x * 2.0 - t * 0.75) * 0.06,
        cos(p.x * 2.5 - t * 0.95) * 0.085 + sin(p.y * 2.2 + t * 0.85) * 0.06
    );
    vec2 wp = p + warp * (1.0 + uMidEnergy * 0.35 + beatBoost * 0.22);

    vec2 d1 = wp - c1;
    vec2 d2 = wp - c2;
    vec2 d3 = wp - c3;
    vec2 d4 = wp - c4;
    float w1 = exp(-dot(d1, d1) * (2.1 / pulse));
    float w2 = exp(-dot(d2, d2) * (2.4 / pulse));
    float w3 = exp(-dot(d3, d3) * (2.9 / (1.0 + uMidEnergy * 0.25)));
    float w4 = exp(-dot(d4, d4) * 2.5);

    // 3. Latent: Paper-shader domain-warped MeshGradient + exact 4x4 Bayer ordered dithering
    float latT = t + beatBoost * 0.18;
    vec2 latP = wp * 1.45 + vec2(sin(wp.y * 3.4 + latT * 1.6), cos(wp.x * 3.1 - latT * 1.3)) * 0.19;
    float latRibbon = 0.5 + 0.5 * sin(latP.x * 2.6 - latP.y * 2.1 + latT * 1.4);
    float latRibbon2 = 0.5 + 0.5 * cos(latP.x * 1.8 + latP.y * 3.2 - latT * 1.1);

    // True 4x4 Bayer ordered dither threshold in [0..1)
    vec2 bc = mod(floor(gl_FragCoord.xy * 0.5), 4.0);
    vec2 bcLo = mod(bc, 2.0);
    vec2 bcHi = floor(bc * 0.5);
    float b2Lo = mod(bcLo.x * 2.0 + bcLo.y * 3.0, 4.0);
    float b2Hi = mod(bcHi.x * 2.0 + bcHi.y * 3.0, 4.0);
    float bayer01 = (b2Lo * 4.0 + b2Hi + 0.5) / 16.0;
    float bayerSigned = bayer01 - 0.5;

    // 4. Monet: Impressionist cover wash + subtle vertical canvas brush streaks
    float streakX = sin(uv.x * 260.0 + sin(uv.y * 12.0 + t) * 1.8) * 0.5 + 0.5;
    float streakFine = sin(uv.x * 540.0 + uv.y * 6.0) * 0.5 + 0.5;
    float monetStreaks = (streakX * 0.65 + streakFine * 0.35) - 0.5;
    float mist = 0.5 + 0.5 * sin(wp.x * 3.1 + wp.y * 2.4 + t * 0.8);

    // 5. Nomand: 5 selectable upstream @paper-design/shaders filters (uNomandEffect 0..4)
    float isNomLens   = step(3.5, uNomandEffect);
    float isNomHalf   = step(2.5, uNomandEffect) * (1.0 - isNomLens);
    float isNomPaper  = step(1.5, uNomandEffect) * (1.0 - step(2.5, uNomandEffect));
    float isNomDither = step(0.5, uNomandEffect) * (1.0 - step(1.5, uNomandEffect));
    float isNomFluted = 1.0 - step(0.5, uNomandEffect);

    // 5a) FlutedGlass: prism-ribbed vertical refraction + cubic highlight ridges
    float ribPhase = fract(uv.x * 34.0);
    float ribLens = sin((ribPhase - 0.5) * 6.2831853) * 0.020;
    float ribPeak = max(0.0, 1.0 - abs(ribPhase - 0.5) * 2.35);
    float ribSpec = (ribPeak * ribPeak * ribPeak) * 0.13;
    vec2 flutedUv = clamp(vec2(covFlipUv.x + ribLens, covFlipUv.y + sin(uv.y * 5.0 + t * 0.4) * 0.006), vec2(0.02), vec2(0.98));
    vec3 flutedSample = texture(uCoverTex, flutedUv).rgb * 0.65
                      + texture(uCoverTex, clamp(flutedUv + vec2(0.014, 0.0), vec2(0.02), vec2(0.98))).rgb * 0.35;

    // 5b) Dithering: 4x4 Bayer ordered pixel quantization
    vec2 pixUv = clamp(floor(covFlipUv * 96.0) / 96.0, vec2(0.02), vec2(0.98));
    vec3 ditherSrc = texture(uCoverTex, pixUv).rgb;
    vec3 ditherQuant = clamp(floor(ditherSrc * 4.0 + bayer01) / 4.0, vec3(0.0), vec3(1.0));

    // 5c) PaperTexture: dual-axis cellulose fiber + soft deckle relief
    float fibA = fract(sin(dot(floor(gl_FragCoord.xy * vec2(0.55, 2.4)), vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
    float fibB = fract(sin(dot(floor(gl_FragCoord.xy * vec2(2.2, 0.5)), vec2(39.346, 11.135))) * 43758.5453) - 0.5;
    float deckle = sin(wp.x * 7.5 + sin(wp.y * 5.2)) * 0.06;
    float paperRelief = fibA * 0.075 + fibB * 0.045 + deckle;

    // 5d) HalftoneDots: authentic hexagonal grid ("hex") circular screen
    float hexScale = 7.0;
    vec2 hg = gl_FragCoord.xy / hexScale;
    float rowOdd = mod(floor(hg.y / 0.8660254), 2.0);
    vec2 hexCell = vec2(fract(hg.x + rowOdd * 0.5) - 0.5, fract(hg.y / 0.8660254) - 0.5);
    float hexDist = length(vec2(hexCell.x, hexCell.y * 0.8660254));
    vec3 htSrc = covSoft;
    float htLum = dot(htSrc, vec3(0.2126, 0.7152, 0.0722));
    float htRad = sqrt(clamp(htLum * 0.92 + 0.08, 0.0, 1.0)) * 0.44;
    float htDot = 1.0 - smoothstep(htRad - 0.08, htRad + 0.08, hexDist);

    // 5e) LensDistortion: radial barrel warp + strong edge RGB chromatic dispersion
    vec2 lCent = (uv - 0.5) * vec2(aspect, 1.0);
    float lR2 = dot(lCent, lCent);
    float lScale = 1.0 - 0.34 * lR2 + 0.055 * lR2 * lR2;
    vec2 lUv = vec2((lCent.x * lScale) / aspect + 0.5, 1.0 - (lCent.y * lScale + 0.5));
    float lR = sqrt(max(lR2, 1e-5));
    vec2 lDir = lCent / lR;
    vec2 lDisp = vec2(lDir.x / aspect, -lDir.y) * (0.016 * smoothstep(0.10, 0.88, lR));
    vec3 lensCov = vec3(
        texture(uCoverTex, clamp(lUv + lDisp, vec2(0.02), vec2(0.98))).r,
        texture(uCoverTex, clamp(lUv,         vec2(0.02), vec2(0.98))).g,
        texture(uCoverTex, clamp(lUv - lDisp, vec2(0.02), vec2(0.98))).b
    );

    // 6. Sora: Deep cosmic twilight nebula sky (150 independent GPU star sprites drawn in Pass 2!)
    float skyGrad = smoothstep(-0.55, 0.55, p.y);
    float nebTerm = p.y + 0.10 - sin(p.x * 1.9 + t * 0.5) * 0.15;
    float nebula = exp(-(nebTerm * nebTerm) * 4.8);
    float nebTerm2 = p.y - 0.22 + cos(p.x * 1.4 - t * 0.35) * 0.16;
    float nebula2 = exp(-(nebTerm2 * nebTerm2) * 6.2);

    // 7. Custom (6th engine - upstream Url / local SD wallpaper with exact object-fit: cover + gentle breath)
    float custAspect = max(uCustomAspect, 0.25);
    vec2 fitScale = vec2(min(1.0, aspect / custAspect), min(1.0, custAspect / aspect));
    float kbZoom = 0.96 - 0.025 * sin(t * 0.19);
    vec2 kbPan = vec2(sin(t * 0.14), cos(t * 0.11)) * 0.015;
    vec2 custUv = (uv - 0.5) * fitScale * kbZoom + 0.5 + kbPan;
    vec2 custFlipUv = clamp(vec2(custUv.x, 1.0 - custUv.y), vec2(0.005), vec2(0.995));
    vec3 custSample = texture(uCustomTex, custFlipUv).rgb;
    float readGrad = mix(0.84, 0.62, clamp(1.0 - uv.y, 0.0, 1.0)); // upstream UrlBackgroundLayer 0.15..0.35 dim

    // Film grain dithering
    vec2 hp = fract((gl_FragCoord.xy + fract(uTime) * 19.0) * vec2(123.34, 456.21));
    hp += dot(hp, hp + 45.32);
    float grainRaw = fract(hp.x * hp.y) - 0.5;

    // --- A. Night mode composition ---
    vec3 meshNight = uColor0 * 0.72;
    meshNight = mix(meshNight, uColor1, clamp(w1 * 0.85, 0.0, 1.0));
    meshNight = mix(meshNight, uColor2, clamp(w2 * 0.78, 0.0, 1.0));
    meshNight += uColor3 * (w3 * 0.36 + w4 * 0.16) * (0.85 + uBassEnergy * 0.38 + beatBoost * 0.22);

    vec3 commonNight = mix(meshNight, covSoft * 0.72 + meshNight * 0.32, 0.62 * hasCov);

    vec3 latentNight = mix(uColor0 * 0.52, uColor1 * 0.94, latRibbon * 0.76);
    latentNight = mix(latentNight, uColor2 * 0.96, latRibbon2 * 0.60);
    latentNight += uColor3 * (0.14 + beatBoost * 0.20 + phasePulse * 0.05) * latRibbon * latRibbon2;
    latentNight += bayerSigned * 0.048;

    vec3 monetBaseN = mix(meshNight, mix(covSoft, uColor1, 0.26) * 0.82, 0.78 * hasCov);
    vec3 monetNight = mix(monetBaseN, mix(uColor1, uColor3, 0.52), mist * 0.20) + vec3(monetStreaks * 0.038);

    // Nomand 5 distinct modes (Night)
    vec3 nomFlutedN = mix(meshNight * 0.90, flutedSample * 0.82, 0.84 * hasCov) + vec3(ribSpec) * mix(vec3(1.0), uColor3, 0.45);
    vec3 nomDitherN = mix(
        clamp(floor(meshNight * 4.0 + bayer01) / 4.0, vec3(0.0), vec3(1.0)),
        mix(ditherQuant * 0.82, uColor3 * (0.35 + 0.55 * bayer01), 0.16),
        0.84 * hasCov);
    vec3 nomPaperN  = mix(meshNight * 0.88, covSoft * 0.78, 0.80 * hasCov) + vec3(paperRelief) * mix(vec3(0.85), uColor3, 0.30);
    vec3 nomHalfN   = mix(uColor0 * 0.42, mix(uColor2, mix(htSrc, uColor3, 0.35), 0.75 * hasCov), htDot * 0.92) + vec3(grainRaw * 0.025);
    vec3 nomLensN   = mix(meshNight * 0.92, lensCov * 0.84, 0.86 * hasCov) + uColor3 * (lR2 * 0.09);
    vec3 nomandNight = nomFlutedN * isNomFluted + nomDitherN * isNomDither + nomPaperN * isNomPaper + nomHalfN * isNomHalf + nomLensN * isNomLens;

    vec3 deepSky = mix(uColor0 * 0.34 + vec3(0.010, 0.016, 0.048), uColor1 * 0.38 + vec3(0.018, 0.028, 0.075), skyGrad);
    vec3 soraNight = mix(meshNight * 0.22, deepSky, 0.82)
                   + uColor3 * nebula * (0.14 + uMidEnergy * 0.14 + beatBoost * 0.08)
                   + uColor2 * nebula2 * (0.09 + uBassEnergy * 0.08);

    vec3 customSrcN = mix(mix(meshNight, covSoft * 0.82, 0.75 * hasCov), custSample, hasCust);
    vec3 customNight = customSrcN * readGrad;

    vec3 nightCol = commonNight * isCommon
                  + latentNight * isLatent
                  + monetNight  * isMonet
                  + nomandNight * isNomand
                  + soraNight   * isSora
                  + customNight * isCustom;

    float nightVig = 1.0 - smoothstep(0.45, 1.28, dist);
    nightCol = nightCol * mix(0.60, 1.0, nightVig) + grainRaw * 0.018;
    nightCol *= mix(uDimFactor, max(uDimFactor, 0.86), isCustom * hasCust);
    nightCol = nightCol / (1.0 + nightCol * 0.30);

    // --- B. Daylight sunlit porcelain-silk composition ---
    vec3 paperBase = mix(vec3(0.945, 0.955, 0.975), clamp(uColor0, vec3(0.86), vec3(0.98)), 0.45);
    vec3 pastel1 = mix(vec3(0.92, 0.94, 0.98), uColor1, 0.44);
    vec3 pastel2 = mix(vec3(0.94, 0.92, 0.98), uColor2, 0.40);
    vec3 pastel3 = mix(vec3(0.98, 0.95, 0.91), uColor3, 0.36);

    vec3 meshDay = mix(paperBase, pastel1, clamp(w1 * 0.56, 0.0, 0.56));
    meshDay = mix(meshDay, pastel2, clamp(w2 * 0.50, 0.0, 0.50));
    meshDay = mix(meshDay, pastel3, clamp((w3 * 0.38 + w4 * 0.18) * (0.9 + uBassEnergy * 0.2), 0.0, 0.42));

    vec3 covPastel = mix(vec3(0.94, 0.95, 0.98), covSoft, 0.36);
    vec3 commonDay = mix(meshDay, covPastel, 0.55 * hasCov);
    vec3 latentDay = mix(mix(paperBase, pastel1, latRibbon * 0.56), pastel2, latRibbon2 * 0.44) + bayerSigned * 0.028;
    vec3 monetDay  = mix(meshDay, covPastel, 0.68 * hasCov) + vec3(monetStreaks * 0.024);

    // Nomand 5 distinct modes (Daylight)
    vec3 nomFlutedD = mix(meshDay, mix(vec3(0.92, 0.94, 0.97), flutedSample, 0.44), 0.74 * hasCov) + vec3(ribSpec * 0.65);
    vec3 nomDitherD = mix(paperBase, mix(vec3(0.90, 0.92, 0.96), ditherQuant, 0.48), 0.72 * hasCov) + bayerSigned * 0.042;
    vec3 nomPaperD  = mix(paperBase, covPastel, 0.62 * hasCov) + vec3(paperRelief * 0.68);
    vec3 nomHalfD   = mix(paperBase, mix(pastel1, pastel2, 0.5), (1.0 - htDot) * 0.38);
    vec3 nomLensD   = mix(meshDay, mix(vec3(0.92, 0.93, 0.97), lensCov, 0.48), 0.76 * hasCov);
    vec3 nomandDay  = nomFlutedD * isNomFluted + nomDitherD * isNomDither + nomPaperD * isNomPaper + nomHalfD * isNomHalf + nomLensD * isNomLens;

    vec3 soraDay   = mix(vec3(0.84, 0.91, 0.99), vec3(0.96, 0.97, 0.99), skyGrad)
                   + pastel3 * nebula * 0.18;
    vec3 customDay = mix(mix(meshDay, covPastel, 0.65 * hasCov), mix(custSample, vec3(0.97, 0.98, 1.0), 0.24), hasCust);

    vec3 dayCol = commonDay * isCommon
                + latentDay * isLatent
                + monetDay  * isMonet
                + nomandDay * isNomand
                + soraDay   * isSora
                + customDay * isCustom;

    float dayVig = 1.0 - smoothstep(0.55, 1.35, dist);
    dayCol = dayCol * mix(0.945, 1.0, dayVig) + grainRaw * 0.011;

    vec3 finalCol = mix(nightCol, dayCol, dayMask);
    FragColor = vec4(clamp(finalCol, vec3(0.0), vec3(1.0)), 1.0);
}
