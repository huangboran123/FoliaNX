#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uTime;
uniform vec2 uResolution;
uniform vec3 uColor0;       // Deep backdrop base
uniform vec3 uColor1;       // Primary cover orb
uniform vec3 uColor2;       // Secondary accent orb
uniform vec3 uColor3;       // Highlight luminance orb
uniform float uBassEnergy;  // [0..1] smoothed low-frequency pulse
uniform float uMidEnergy;   // [0..1] smoothed vocal/mid energy
uniform float uBeatImpact;  // [0..1] real-time beat punch envelope
uniform float uDimFactor;   // [0..1] dimness for home/dark mode
uniform float uStyleMode;   // 0: Common Fluid, 1: Latent, 2: Monet, 3: Nomand, 4: Sora
uniform float uDaylight;    // 0: Night, 1: Daylight porcelain silk
uniform sampler2D uCoverTex;// 64x64 real album cover texture
uniform float uHasCover;    // 1.0 when real cover texture is uploaded

void main() {
    // Strictly branchless single-exit main() with zero early returns or subroutines:
    // Maxwell (Tegra X1) + Switch emulator (Yuzu/Eden/Ryujinx) 100% safe & ultra-fast.
    vec2 uv = vUv;
    float aspect = uResolution.x / max(uResolution.y, 1.0);
    vec2 p = (uv - 0.5) * vec2(aspect, 1.0);
    float dist = length(p);

    float beatBoost = clamp(uBeatImpact, 0.0, 1.0);
    float t = uTime * 0.24;
    float pulse = 1.0 + uBassEnergy * 0.22 + beatBoost * 0.16;

    // Style masks: 0=Common(Fluid), 1=Latent, 2=Monet, 3=Nomand, 4=Sora
    float isSora   = step(3.5, uStyleMode);
    float isNomand = step(2.5, uStyleMode) * (1.0 - isSora);
    float isMonet  = step(1.5, uStyleMode) * (1.0 - step(2.5, uStyleMode));
    float isLatent = step(0.5, uStyleMode) * (1.0 - step(1.5, uStyleMode));
    float isCommon = 1.0 - step(0.5, uStyleMode);
    float dayMask  = clamp(uDaylight, 0.0, 1.0);
    float hasCov   = clamp(uHasCover, 0.0, 1.0);

    // 1. Real soft-focus blurred album cover sample (5-tap wide disc blur for authentic FluidBackground & Monet)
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

    // 3. Latent: Paper-shader inspired domain-warped MeshGradient + ordered Bayer dithering
    vec2 latP = wp * 1.45 + vec2(sin(wp.y * 3.4 + t * 1.6), cos(wp.x * 3.1 - t * 1.3)) * 0.18;
    float latRibbon = 0.5 + 0.5 * sin(latP.x * 2.6 - latP.y * 2.1 + t * 1.4);
    float latRibbon2 = 0.5 + 0.5 * cos(latP.x * 1.8 + latP.y * 3.2 - t * 1.1);
    vec2 bayerCoord = mod(floor(gl_FragCoord.xy * 0.5), 4.0);
    float bayerIdx = bayerCoord.x + bayerCoord.y * 4.0;
    float bayerVal = fract(sin(bayerIdx * 12.9898 + 4.1414) * 43758.5453) - 0.5;

    // 4. Monet: Impressionist cover wash + subtle vertical canvas brush streaks
    float streakX = sin(uv.x * 260.0 + sin(uv.y * 12.0 + t) * 1.8) * 0.5 + 0.5;
    float streakFine = sin(uv.x * 540.0 + uv.y * 6.0) * 0.5 + 0.5;
    float monetStreaks = (streakX * 0.65 + streakFine * 0.35) - 0.5;
    float mist = 0.5 + 0.5 * sin(wp.x * 3.1 + wp.y * 2.4 + t * 0.8);

    // 5. Nomand: Fluted Glass vertical ribbed refraction + Halftone dots + Chromatic dispersion + Paper fiber
    float ribCount = 34.0;
    float ribPhase = fract(uv.x * ribCount);
    float ribLens = sin((ribPhase - 0.5) * 6.2831853) * 0.016;
    float ribPeak = max(0.0, 1.0 - abs(ribPhase - 0.5) * 2.4);
    float ribSpec = (ribPeak * ribPeak * ribPeak) * 0.10;
    vec2 nomUv = clamp(vec2(covFlipUv.x + ribLens, covFlipUv.y + sin(uv.y * 6.0 + t * 0.5) * 0.008), vec2(0.02), vec2(0.98));
    float dispOff = 0.008 + 0.006 * dist;
    vec3 nomCov = vec3(
        texture(uCoverTex, clamp(nomUv + vec2(dispOff, 0.0), vec2(0.02), vec2(0.98))).r,
        texture(uCoverTex, nomUv).g,
        texture(uCoverTex, clamp(nomUv - vec2(dispOff, 0.0), vec2(0.02), vec2(0.98))).b
    );
    vec2 htCell = fract(gl_FragCoord.xy / 5.5) - 0.5;
    float htDot = smoothstep(0.36, 0.16, length(htCell));
    float paperFiber = (fract(sin(dot(floor(gl_FragCoord.xy * vec2(0.6, 2.2)), vec2(12.9898, 78.233))) * 43758.5453) - 0.5);

    // 6. Sora: Multi-layer GPU twinkling starfield + twilight aurora nebula
    float skyGrad = smoothstep(-0.55, 0.55, p.y);
    float nebTerm = p.y + 0.10 - sin(p.x * 1.9 + t * 0.5) * 0.15;
    float nebula = exp(-(nebTerm * nebTerm) * 4.8);
    // Layer A (fine distant stars) + Layer B (bright foreground drifting stars)
    vec2 starUv1 = uv * vec2(52.0, 29.0) + vec2(uTime * 0.045, 0.0);
    vec2 sg1 = floor(starUv1);
    vec2 sf1 = fract(starUv1) - 0.5;
    float sr1 = fract(sin(dot(sg1, vec2(127.1, 311.7))) * 43758.5453);
    float sExist1 = step(0.905, sr1);
    vec2 sOff1 = (vec2(fract(sr1 * 17.3), fract(sr1 * 41.7)) - 0.5) * 0.55;
    float sBlink1 = 0.35 + 0.65 * sin(uTime * (1.2 + fract(sr1 * 7.1) * 2.4) + sr1 * 62.8);
    float star1 = sExist1 * smoothstep(0.18, 0.02, length(sf1 - sOff1)) * sBlink1;

    vec2 starUv2 = uv * vec2(24.0, 14.0) + vec2(uTime * 0.095, sin(uv.x * 3.0) * 0.08);
    vec2 sg2 = floor(starUv2);
    vec2 sf2 = fract(starUv2) - 0.5;
    float sr2 = fract(sin(dot(sg2, vec2(269.5, 183.3))) * 43758.5453);
    float sExist2 = step(0.925, sr2);
    vec2 sOff2 = (vec2(fract(sr2 * 23.1), fract(sr2 * 59.3)) - 0.5) * 0.5;
    float sBlink2 = 0.40 + 0.60 * sin(uTime * (0.9 + fract(sr2 * 11.3) * 2.0) + sr2 * 31.4);
    float star2 = sExist2 * smoothstep(0.22, 0.02, length(sf2 - sOff2)) * sBlink2;
    float starAccentMix = step(0.96, sr2);

    // Film grain dithering
    vec2 hp = fract((gl_FragCoord.xy + fract(uTime) * 19.0) * vec2(123.34, 456.21));
    hp += dot(hp, hp + 45.32);
    float grainRaw = fract(hp.x * hp.y) - 0.5;

    // --- A. Night mode composition ---
    vec3 meshNight = uColor0 * 0.72;
    meshNight = mix(meshNight, uColor1, clamp(w1 * 0.85, 0.0, 1.0));
    meshNight = mix(meshNight, uColor2, clamp(w2 * 0.78, 0.0, 1.0));
    meshNight += uColor3 * (w3 * 0.36 + w4 * 0.16) * (0.85 + uBassEnergy * 0.38 + beatBoost * 0.22);

    // 0: Common Fluid (real soft-focus cover blended smoothly with mesh orbs)
    vec3 commonNight = mix(meshNight, covSoft * 0.72 + meshNight * 0.32, 0.62 * hasCov);

    // 1: Latent (MeshGradient + Bayer Dither + subtle diagonal beat gleam)
    vec3 latentNight = mix(uColor0 * 0.55, uColor1 * 0.92, latRibbon * 0.75);
    latentNight = mix(latentNight, uColor2 * 0.95, latRibbon2 * 0.58);
    latentNight += uColor3 * (0.14 + beatBoost * 0.18) * latRibbon * latRibbon2;
    latentNight += bayerVal * 0.042;

    // 2: Monet (cover oil wash + vertical canvas streaks + gentle mist)
    vec3 monetBaseN = mix(meshNight, mix(covSoft, uColor1, 0.28) * 0.82, 0.78 * hasCov);
    vec3 monetNight = mix(monetBaseN, mix(uColor1, uColor3, 0.52), mist * 0.20) + vec3(monetStreaks * 0.036);

    // 3: Nomand (fluted glass ribs + dispersion + halftone + paper grain)
    vec3 nomBaseN = mix(meshNight * 0.92, nomCov * 0.78, 0.82 * hasCov);
    vec3 nomandNight = nomBaseN + vec3(ribSpec) * mix(vec3(1.0), uColor3, 0.5)
                     + uColor3 * (htDot * 0.045) + vec3(paperFiber * 0.025);

    // 4: Sora (deep cosmic sky + nebula + GPU twinkling stars)
    vec3 deepSky = mix(uColor0 * 0.38 + vec3(0.012, 0.020, 0.055), uColor1 * 0.42 + vec3(0.020, 0.032, 0.085), skyGrad);
    vec3 starColN = mix(vec3(0.92, 0.96, 1.0), mix(uColor3, vec3(1.0, 0.88, 0.62), 0.45), starAccentMix);
    vec3 soraNight = mix(meshNight * 0.28, deepSky, 0.78)
                   + uColor3 * nebula * (0.15 + uMidEnergy * 0.14 + beatBoost * 0.08)
                   + starColN * (star1 * 0.75 + star2 * 1.05);

    vec3 nightCol = commonNight * isCommon
                  + latentNight * isLatent
                  + monetNight  * isMonet
                  + nomandNight * isNomand
                  + soraNight   * isSora;

    float nightVig = 1.0 - smoothstep(0.45, 1.28, dist);
    nightCol = nightCol * mix(0.58, 1.0, nightVig) + grainRaw * 0.020;
    nightCol *= uDimFactor;
    nightCol = nightCol / (1.0 + nightCol * 0.32);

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
    vec3 latentDay = mix(mix(paperBase, pastel1, latRibbon * 0.55), pastel2, latRibbon2 * 0.42) + bayerVal * 0.026;
    vec3 monetDay  = mix(meshDay, covPastel, 0.68 * hasCov) + vec3(monetStreaks * 0.024);
    vec3 nomDayCov = mix(vec3(0.93, 0.94, 0.97), nomCov, 0.42);
    vec3 nomandDay = mix(meshDay, nomDayCov, 0.72 * hasCov) + vec3(ribSpec * 0.65) - vec3(htDot * 0.028) + vec3(paperFiber * 0.020);
    vec3 soraDay   = mix(vec3(0.85, 0.91, 0.99), vec3(0.96, 0.97, 0.99), skyGrad)
                   + mix(uColor1, vec3(0.96, 0.78, 0.42), 0.45) * (star1 * 0.24 + star2 * 0.38);

    vec3 dayCol = commonDay * isCommon
                + latentDay * isLatent
                + monetDay  * isMonet
                + nomandDay * isNomand
                + soraDay   * isSora;

    float dayVig = 1.0 - smoothstep(0.55, 1.35, dist);
    dayCol = dayCol * mix(0.945, 1.0, dayVig) + grainRaw * 0.011;

    vec3 finalCol = mix(nightCol, dayCol, dayMask);
    FragColor = vec4(clamp(finalCol, vec3(0.0), vec3(1.0)), 1.0);
}
