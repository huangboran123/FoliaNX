#pragma once

#include "folia/app/folia_app.hpp"
#include "folia/lyric_parser.hpp"
#include "folia/types.hpp"

#include <nanovg.h>

namespace folia::app {

// Direct Switch-native 60fps port of chthollyphile/folia-major visualizers:
// - Shared Folia GeometricBackground (Latent) & Sora Starfield layers
// - 8 signature lyric stages: Classic, Fume, Lumiere, Partita, Cadenza, Pendolo, Tilt, Cappella
// - Compact floating Folia stage capsule + auto-fading chrome & touch hit-testing
class LyricStageRenderer {
public:
    void draw(
        NVGcontext* vg,
        float width,
        float height,
        float dtSec,
        float timeSec,
        FoliaAppController& app,
        float chromeAlpha,
        float transitionMix = 1.0f,
        bool hideClassicCover = false);

    // Called when entering Stage from Home so kinetic lyrics and scroll spring unfurl cleanly
    void onEnterStage();

    // Hit-test helpers for handheld touch interaction
    bool hitTestPanelHandle(float px, float py, float width, float height) const;
    bool hitTestBackButton(float px, float py) const;
    bool hitTestPlayPause(float px, float py, float width, float height) const;
    bool hitTestProgressBar(float px, float py, float width, float height, double& outRatio) const;

private:
    void drawGeometricLayer(NVGcontext* vg, float w, float h, float timeSec, const ThemePalette& pal, unsigned int seed, bool subtle);
    void drawStarfieldLayer(NVGcontext* vg, float w, float h, float timeSec, const ThemePalette& pal, float leftFadeX);
    void drawStageSubtitle(NVGcontext* vg, float w, float h, const std::string& translation, const ThemePalette& pal);

    void drawClassic(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, const ThemePalette& pal, const AudioBands& bands, int coverHandle, const std::optional<Track>& track, bool hideCover);
    void drawFume(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawLumiere(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawPartita(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawCadenza(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawPendolo(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, int coverHandle, const std::optional<Track>& track);
    void drawTilt(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawCappella(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, int coverHandle, const std::optional<Track>& track, FoliaAppController& app);

    void drawKaraokeLine(NVGcontext* vg, float x, float y, float fontSize, const char* fontName, int align, const LyricLine& line, const LyricQueryState& q, bool isActive, float opacity, const ThemePalette& pal);
    void drawBottomCapsule(NVGcontext* vg, float w, float h, FoliaAppController& app, float chromeAlpha);
    void drawSpectrumRibbon(NVGcontext* vg, float x, float y, float w, float h, const AudioBands& bands, const ThemePalette& pal, float alpha);

    // Critically damped spring states for organic 60fps motion
    float smoothLinePos_ = 0.0f;
    float smoothLineVel_ = 0.0f;
    float fumeCamX_ = 0.0f;
    float fumeCamVel_ = 0.0f;
    int lastActiveLine_ = -1;
    float lineEnterTimer_ = 0.0f;

    // Smoothed audio bands (matches Folia Framer Motion useSpring {stiffness:300, damping:30})
    float smoothBass_ = 0.0f;
    float smoothMid_ = 0.0f;
    float smoothTreble_ = 0.0f;
    float smoothPower_ = 0.0f;

    // Pendolo horological clockwork angles
    float pendoloEscapement_ = 0.0f;
    float pendoloSecondAngle_ = 0.0f;
    int pendoloLastSec_ = -1;

    // Layer opacity multiplier so nested nvgGlobalAlpha calls compose cleanly during Home<->Stage transitions
    float stageLayerAlpha_ = 1.0f;
    bool pendingLinePrime_ = false;
};

} // namespace folia::app
