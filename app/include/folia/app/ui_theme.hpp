#pragma once

#include "folia/types.hpp"

#include <nanovg.h>

#include <algorithm>

namespace folia::app {

// Adaptive Night / Daylight UI tokens ported from folia-major/src/components/modal/settings/kit/kitTheme.ts.
// Guarantees crisp high-contrast typography, harmonious glass surfaces, and legible accents in both modes.
struct UiTokens {
    bool isDaylight = false;

    // Glass surface layers
    NVGcolor panelBg{};        // Large cards / sidebars / track lists / settings columns
    NVGcolor panelBgStrong{};  // Bottom dock / floating popovers / UnifiedPanel shell
    NVGcolor pillBg{};         // Floating chrome pills / stage pills
    NVGcolor pillActiveBg{};   // Active pill in UnifiedPanel TabDock
    NVGcolor pillActiveText{}; // Text inside UnifiedPanel active pill
    NVGcolor subPillActive{};  // Legacy secondary accent tint
    NVGcolor itemBg{};         // Idle row / button fill
    NVGcolor itemAltBg{};      // Slightly elevated secondary button fill
    NVGcolor itemActiveBg{};   // Selected/focused row fill

    // Folia Grid3DHomeTabs + pillChrome.ts recessed segmented navigation tokens
    NVGcolor navTrayBg{};      // Soft translucent recessed outer tray (bg-black/6 daylight, bg-white/10 night)
    NVGcolor navTrayBorder{};  // Whisper hairline around recessed tray
    NVGcolor navActiveBg{};    // Elevated pure white active tab pill (bg-white shadow-sm)
    NVGcolor navActiveText{};  // Crisp dark charcoal label on white active pill
    NVGcolor subTrayBg{};      // Lighter recessed secondary sub-tab tray (bg-black/5 daylight, bg-white/8 night)
    NVGcolor subActiveBg{};    // Tonal secondary active highlight (bg-black/10 daylight, bg-white/16 night)
    NVGcolor subActiveText{};  // Strong text on secondary active tab (never competes with primary white pill)
    NVGcolor keycapBg{};       // Subtle Switch bumper/button keycap pill ([L], [R], [X], [ZL])
    NVGcolor keycapText{};     // Keycap label text

    // Borders & hairlines
    NVGcolor border{};
    NVGcolor borderStrong{};
    NVGcolor divider{};

    // Typography & icons
    NVGcolor textPrimary{};
    NVGcolor textSecondary{};
    NVGcolor textMuted{};
    NVGcolor accent{};
    NVGcolor onAccent{};       // High-contrast label drawn on top of solid accent pills

    // Controls & progress
    NVGcolor trackBg{};
    NVGcolor trackFill{};
    NVGcolor playBtnBg{};
    NVGcolor playBtnFg{};
    NVGcolor handleBg{};
    NVGcolor handleFg{};
    NVGcolor avatarRing{};
    NVGcolor badgeMutedBg{};
    NVGcolor scrimColor{};     // CoverFlow non-focused card depth scrim
};

inline NVGcolor palNvg(const RgbColor& c, float a = 1.0f) {
    return nvgRGBAf(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f));
}

inline UiTokens makeUiTokens(const ThemePalette& pal) {
    UiTokens t;
    t.isDaylight = pal.isDaylight;

    if (!pal.isDaylight) {
        // Deep nocturnal frosted obsidian glass (classic Folia dark aesthetic)
        t.panelBg        = nvgRGBA(14, 18, 30, 168);
        t.panelBgStrong  = nvgRGBA(18, 22, 36, 232);
        t.pillBg         = nvgRGBA(16, 20, 32, 178);
        t.pillActiveBg   = nvgRGBA(255, 255, 255, 245);
        t.pillActiveText = nvgRGB(18, 22, 34);
        t.subPillActive  = nvgRGBA(255, 255, 255, 42);
        t.itemBg         = nvgRGBA(255, 255, 255, 11);
        t.itemAltBg      = nvgRGBA(255, 255, 255, 22);
        t.itemActiveBg   = palNvg(pal.accent, 0.34f);

        t.navTrayBg      = nvgRGBA(255, 255, 255, 24);
        t.navTrayBorder  = nvgRGBA(255, 255, 255, 30);
        t.navActiveBg    = nvgRGBA(255, 255, 255, 244);
        t.navActiveText  = nvgRGB(18, 24, 38);
        t.subTrayBg      = nvgRGBA(255, 255, 255, 20);
        t.subActiveBg    = nvgRGBA(255, 255, 255, 44);
        t.subActiveText  = nvgRGBA(255, 255, 255, 242);
        t.keycapBg       = nvgRGBA(255, 255, 255, 22);
        t.keycapText     = nvgRGBA(230, 236, 248, 205);

        t.border         = nvgRGBA(255, 255, 255, 30);
        t.borderStrong   = nvgRGBA(255, 255, 255, 52);
        t.divider        = nvgRGBA(255, 255, 255, 28);

        t.textPrimary    = palNvg(pal.textPrimary, 0.97f);
        t.textSecondary  = palNvg(pal.textSecondary, 0.84f);
        t.textMuted      = palNvg(pal.textSecondary, 0.62f);
        t.accent         = palNvg(pal.accent, 1.0f);
        t.onAccent       = nvgRGB(255, 255, 255);

        t.trackBg        = nvgRGBA(255, 255, 255, 42);
        t.trackFill      = nvgRGB(255, 255, 255);
        t.playBtnBg      = nvgRGBA(255, 255, 255, 240);
        t.playBtnFg      = nvgRGB(16, 20, 32);
        t.handleBg       = nvgRGBA(255, 255, 255, 24);
        t.handleFg       = nvgRGB(255, 255, 255);
        t.avatarRing     = nvgRGBA(20, 24, 38, 250);
        t.badgeMutedBg   = nvgRGBA(20, 24, 38, 210);
        t.scrimColor     = nvgRGBA(6, 10, 20, 255);
    } else {
        // Luminous sunlit porcelain frosted glass (matches Folia kitTheme.ts daylight tokens)
        // Ensure accent has rich, legible depth on white frosted surfaces
        const float aLum = 0.2126f * pal.accent.r + 0.7152f * pal.accent.g + 0.0722f * pal.accent.b;
        RgbColor richAcc = pal.accent;
        if (aLum > 0.44f && aLum > 1e-4f) {
            const float s = 0.40f / aLum;
            richAcc.r = std::clamp(richAcc.r * s, 0.0f, 1.0f);
            richAcc.g = std::clamp(richAcc.g * s, 0.0f, 1.0f);
            richAcc.b = std::clamp(richAcc.b * s, 0.0f, 1.0f);
        }

        t.panelBg        = nvgRGBA(255, 255, 255, 198);
        t.panelBgStrong  = nvgRGBA(252, 253, 255, 236);
        t.pillBg         = nvgRGBA(255, 255, 255, 194);
        t.pillActiveBg   = nvgRGBA(20, 25, 38, 238);
        t.pillActiveText = nvgRGB(255, 255, 255);
        t.subPillActive  = palNvg(richAcc, 0.16f);
        t.itemBg         = nvgRGBA(15, 23, 42, 12);
        t.itemAltBg      = nvgRGBA(15, 23, 42, 22);
        t.itemActiveBg   = palNvg(richAcc, 0.16f);

        t.navTrayBg      = nvgRGBA(15, 23, 42, 17);
        t.navTrayBorder  = nvgRGBA(15, 23, 42, 20);
        t.navActiveBg    = nvgRGBA(255, 255, 255, 250);
        t.navActiveText  = nvgRGB(18, 24, 38);
        t.subTrayBg      = nvgRGBA(15, 23, 42, 13);
        t.subActiveBg    = nvgRGBA(15, 23, 42, 26);
        t.subActiveText  = nvgRGBA(18, 24, 38, 238);
        t.keycapBg       = nvgRGBA(15, 23, 42, 16);
        t.keycapText     = nvgRGBA(72, 84, 106, 215);

        t.border         = nvgRGBA(15, 23, 42, 28);
        t.borderStrong   = nvgRGBA(15, 23, 42, 48);
        t.divider        = nvgRGBA(15, 23, 42, 24);

        t.textPrimary    = nvgRGBA(18, 24, 38, 248);  // Deep ink charcoal (#121826, >13:1 contrast)
        t.textSecondary  = nvgRGBA(72, 84, 106, 236); // Cool slate (#48546A, >6:1 contrast)
        t.textMuted      = nvgRGBA(106, 118, 138, 220);
        t.accent         = palNvg(richAcc, 1.0f);
        t.onAccent       = nvgRGB(255, 255, 255);

        t.trackBg        = nvgRGBA(15, 23, 42, 34);
        t.trackFill      = palNvg(richAcc, 0.96f);
        t.playBtnBg      = nvgRGBA(20, 26, 40, 242);
        t.playBtnFg      = nvgRGB(255, 255, 255);
        t.handleBg       = nvgRGBA(15, 23, 42, 20);
        t.handleFg       = nvgRGB(22, 28, 42);
        t.avatarRing     = nvgRGBA(252, 253, 255, 252);
        t.badgeMutedBg   = nvgRGBA(255, 255, 255, 224);
        t.scrimColor     = nvgRGBA(238, 242, 248, 255);
    }

    return t;
}

} // namespace folia::app
