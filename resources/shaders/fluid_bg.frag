#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uTime;
uniform vec2 uResolution;
uniform vec3 uColor0;      // Deep backdrop base
uniform vec3 uColor1;      // Primary cover orb
uniform vec3 uColor2;      // Secondary accent orb
uniform vec3 uColor3;      // Highlight luminance orb
uniform float uBassEnergy; // [0..1] smoothed low-frequency pulse
uniform float uMidEnergy;  // [0..1] smoothed vocal/mid energy
uniform float uDimFactor;  // [0..1] dimness for home/dark mode
uniform float uStyleMode;  // 0: Fluid, 1: Latent, 2: Monet, 3: Sora
uniform float uDaylight;   // 0: Night, 1: Daylight porcelain silk

void main() {
    // Fully branchless single-exit main() with no early returns or subroutine calls:
    // prevents Mesa Nouveau (gm107) from emitting Maxwell PRET/RET instructions that
    // Switch emulators (Yuzu/Eden/Lichii) cannot recompile, while running faster on real hardware.
    vec2 uv = vUv;
    float aspect = uResolution.x / max(uResolution.y, 1.0);
    vec2 p = (uv - 0.5) * vec2(aspect, 1.0);
    float dist = length(p);

    float t = uTime * 0.24;
    float pulse = 1.0 + uBassEnergy * 0.22;

    // 4 organic drifting orbs inspired by Folia Fluid / Monet backgrounds (inlined)
    vec2 c1 = vec2(-0.32,  0.18) + vec2(0.28, 0.22) * vec2(sin(t * 0.71 + 0.2), cos(t * 0.53 + 1.1));
    vec2 c2 = vec2( 0.34, -0.14) + vec2(0.26, 0.24) * vec2(sin(t * 0.59 + 2.4), cos(t * 0.83 + 0.5));
    vec2 c3 = vec2( 0.04,  0.28) + vec2(0.34, 0.18) * vec2(sin(t * 0.47 + 4.1), cos(t * 0.67 + 2.7));
    vec2 c4 = vec2(-0.18, -0.26) + vec2(0.30, 0.20) * vec2(sin(t * 0.63 + 1.6), cos(t * 0.41 + 3.8));

    // Gentle liquid domain warp
    vec2 warp = vec2(
        sin(p.y * 2.6 + t * 1.1) * 0.08 + cos(p.x * 1.9 - t * 0.7) * 0.06,
        cos(p.x * 2.4 - t * 0.9) * 0.08 + sin(p.y * 2.1 + t * 0.8) * 0.06
    );
    vec2 wp = p + warp * (1.0 + uMidEnergy * 0.35);

    vec2 d1 = wp - c1;
    vec2 d2 = wp - c2;
    vec2 d3 = wp - c3;
    vec2 d4 = wp - c4;
    float w1 = exp(-dot(d1, d1) * (2.2 / pulse));
    float w2 = exp(-dot(d2, d2) * (2.5 / pulse));
    float w3 = exp(-dot(d3, d3) * (3.0 / (1.0 + uMidEnergy * 0.25)));
    float w4 = exp(-dot(d4, d4) * 2.6);

    // Style masks (0: Fluid, 1: Latent, 2: Monet, 3: Sora)
    float isSora   = step(2.5, uStyleMode);
    float isMonet  = step(1.5, uStyleMode) * (1.0 - isSora);
    float isLatent = step(0.5, uStyleMode) * (1.0 - step(1.5, uStyleMode));
    float dayMask  = clamp(uDaylight, 0.0, 1.0);

    // Shared atmospheric waves & film grain dithering (inlined hash21)
    float skyGrad = smoothstep(-0.55, 0.55, p.y);
    float mist = 0.5 + 0.5 * sin(wp.x * 3.1 + wp.y * 2.4 + t * 0.8);
    vec2 hp = fract((gl_FragCoord.xy + fract(uTime) * 19.0) * vec2(123.34, 456.21));
    hp += dot(hp, hp + 45.32);
    float grainRaw = fract(hp.x * hp.y) - 0.5;

    // --- 1. Daylight sunlit porcelain-silk palette ---
    vec3 paperBase = mix(vec3(0.945, 0.955, 0.975), clamp(uColor0, vec3(0.86), vec3(0.98)), 0.45);
    vec3 pastel1 = mix(vec3(0.92, 0.94, 0.98), uColor1, 0.44);
    vec3 pastel2 = mix(vec3(0.94, 0.92, 0.98), uColor2, 0.40);
    vec3 pastel3 = mix(vec3(0.98, 0.95, 0.91), uColor3, 0.36);

    vec3 dayCol = mix(paperBase, pastel1, clamp(w1 * 0.56, 0.0, 0.56));
    dayCol = mix(dayCol, pastel2, clamp(w2 * 0.50, 0.0, 0.50));
    dayCol = mix(dayCol, pastel3, clamp((w3 * 0.38 + w4 * 0.18) * (0.9 + uBassEnergy * 0.2), 0.0, 0.42));

    vec3 daySora = mix(vec3(0.86, 0.92, 0.99), vec3(0.96, 0.97, 0.99), skyGrad);
    dayCol = mix(dayCol, daySora, 0.48 * isSora);
    dayCol = mix(dayCol, mix(pastel1, pastel3, 0.55), mist * 0.20 * isMonet);
    dayCol = mix(dayCol, vec3(0.945, 0.953, 0.972), 0.32 * isLatent);

    float dayVig = 1.0 - smoothstep(0.55, 1.35, dist);
    dayCol = dayCol * mix(0.945, 1.0, dayVig) + grainRaw * 0.012;

    // --- 2. Nocturnal velvety deep atmospheric palette ---
    vec3 nightCol = uColor0 * 0.72;
    nightCol = mix(nightCol, uColor1, clamp(w1 * 0.85, 0.0, 1.0));
    nightCol = mix(nightCol, uColor2, clamp(w2 * 0.78, 0.0, 1.0));
    nightCol += uColor3 * (w3 * 0.36 + w4 * 0.16) * (0.85 + uBassEnergy * 0.40);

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

    float nightVig = 1.0 - smoothstep(0.45, 1.25, dist);
    nightCol = nightCol * mix(0.58, 1.0, nightVig) + grainRaw * 0.024;
    nightCol *= uDimFactor;
    nightCol = nightCol / (1.0 + nightCol * 0.35);
    nightCol = pow(max(nightCol, vec3(0.0001)), vec3(0.95));

    vec3 finalCol = mix(nightCol, dayCol, dayMask);
    FragColor = vec4(clamp(finalCol, vec3(0.0), vec3(1.0)), 1.0);
}
