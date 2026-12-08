#pragma once

#include "folia/app/folia_app.hpp"
#include "folia/app/lyric_choreography.hpp"
#include "folia/app/stage_gl_effects.hpp"
#include "folia/lyric_parser.hpp"
#include "folia/types.hpp"

#include <nanovg.h>

#include <array>
#include <cstdint>
#include <string>

namespace folia::app {

// Direct Switch-native 60fps port of chthollyphile/folia-major visualizers:
// - Classic kept untouched (signature left-cover + right-scrolling karaoke)
// - 7 upstream-faithful non-Classic visualizers powered by StageGlEffects (Lumiere
//   volumetric lightFieldShader + Dual-Kawase Bloom), SongProgramCompiler (10 optical rigs
//   & full-song Fume magazine layout), KineticWordPool (GlowWord), and real-time drum/beat sync
// - Smooth softFocus style-switch crossfade transition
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
        bool hideClassicCover = false,
        unsigned int bgTexId = 0);

    // Called when entering Stage from Home so kinetic lyrics and scroll spring unfurl cleanly
    void onEnterStage();

    // Hit-test helpers for handheld touch interaction
    bool hitTestPanelHandle(float px, float py, float width, float height) const;
    bool hitTestBackButton(float px, float py) const;
    bool hitTestPlayPause(float px, float py, float width, float height) const;
    bool hitTestProgressBar(float px, float py, float width, float height, double& outRatio) const;

private:
    void drawStageByStyle(
        NVGcontext* vg,
        VisualizerStyle style,
        float w,
        float h,
        float dtSec,
        float timeSec,
        const LyricDocument& doc,
        const LyricQueryState& q,
        double curSec,
        const ThemePalette& pal,
        const AudioBands& bands,
        const std::optional<Track>& track,
        FoliaAppController& app,
        unsigned int trackSeed,
        bool hideClassicCover,
        unsigned int bgTexId);

    void drawGeometricLayer(NVGcontext* vg, float w, float h, float timeSec, const ThemePalette& pal, unsigned int seed, bool subtle);
    void drawStarfieldLayer(NVGcontext* vg, float w, float h, float timeSec, const ThemePalette& pal, float leftFadeX);
    void drawStageSubtitle(NVGcontext* vg, float w, float h, const std::string& translation, const ThemePalette& pal);

    void drawClassic(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, const ThemePalette& pal, const AudioBands& bands, int coverHandle, const std::optional<Track>& track, bool hideCover);
    void drawFume(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawLumiere(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawPartita(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawCadenza(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawPendolo(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, int coverHandle, const std::optional<Track>& track);
    void drawTilt(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawCappella(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, int coverHandle, const std::optional<Track>& track, FoliaAppController& app);
    void drawHanabi(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawMetaphor(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawCladdagh(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawMonet(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, const AudioBands& bands, float timeSec, int coverHandle, const std::optional<Track>& track);
    void drawStill(NVGcontext* vg, float w, float h, const LyricDocument& doc, const LyricQueryState& q, const ThemePalette& pal, const std::optional<Track>& track);
    void drawSonnet(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track, unsigned int bgTexId);
    void drawTempera(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawDiorama(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawNebbia(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);
    void drawMachi(NVGcontext* vg, float w, float h, float dtSec, const LyricDocument& doc, const LyricQueryState& q, double curSec, const ThemePalette& pal, float timeSec, const std::optional<Track>& track);

    void drawKaraokeLine(NVGcontext* vg, float x, float y, float fontSize, const char* fontName, int align, const LyricLine& line, const LyricQueryState& q, bool isActive, float opacity, const ThemePalette& pal);
    void drawBottomCapsule(NVGcontext* vg, float w, float h, FoliaAppController& app, float chromeAlpha);
    void drawSpectrumRibbon(NVGcontext* vg, float x, float y, float w, float h, const AudioBands& bands, const ThemePalette& pal, float alpha);

    // GPU optical multi-pass effects (Lumiere volumetric light field + Dual-Kawase HDR Bloom)
    StageGlEffects glFx_;

    // Compiled whole-song choreography (paragraphs, chorus flags, Lumiere 10 rigs, Fume magazine world)
    SongProgram songProgram_;
    std::string compiledTrackKey_;
    std::size_t compiledLineCount_ = 0;

    // GlowWord 3-state Framer-Motion spring pool (Partita & Cadenza)
    KineticWordPool wordPool_;

    // Critically damped spring states for organic 60fps motion
    float smoothLinePos_ = 0.0f;
    float smoothLineVel_ = 0.0f;
    int lastActiveLine_ = -1;
    float lineEnterTimer_ = 0.0f;

    // Fume 2D critically-damped spring magazine camera
    float fumeCamX_ = 0.0f;
    float fumeCamVelX_ = 0.0f;
    float fumeCamY_ = 0.0f;
    float fumeCamVelY_ = 0.0f;
    float fumeCamZoom_ = 1.0f;
    float fumeCamZoomVel_ = 0.0f;
    bool fumeCamPrimed_ = false;

    // Smoothed audio bands & real-time drum/beat envelopes
    float smoothBass_ = 0.0f;
    float smoothMid_ = 0.0f;
    float smoothTreble_ = 0.0f;
    float smoothPower_ = 0.0f;
    float smoothKick_ = 0.0f;
    float smoothSnare_ = 0.0f;
    float smoothHihat_ = 0.0f;
    float smoothBeat_ = 0.0f;
    float smoothDownbeat_ = 0.0f;
    std::uint32_t lastBeatCount_ = 0;

    // Pendolo horological clockwork + under-damped detent + real drumhead physics
    float pendoloEscapement_ = 0.0f;
    float pendoloSecondAngle_ = 0.0f;
    int pendoloLastSec_ = -1;
    float pendoloDetentAngle_ = 0.0f;
    float pendoloDetentVel_ = 0.0f;
    float pendoloDrumBulge_ = 0.0f;
    float pendoloDrumBulgeVel_ = 0.0f;
    float pendoloSnareTilt_ = 0.0f;
    float pendoloSnareTiltVel_ = 0.0f;
    float pendoloShockAge_ = -1.0f;
    float pendoloShakeX_ = 0.0f;
    float pendoloShakeY_ = 0.0f;

    // Smooth softFocus visualizer style-switch & track-handoff crossfade
    VisualizerStyle currentStyle_ = VisualizerStyle::Classic;
    VisualizerStyle prevStyle_ = VisualizerStyle::Classic;
    float styleTrans_ = 1.0f;
    bool styleInit_ = false;
    float trackHandoffTrans_ = 1.0f;

    // Phase 2 runtime states (Hanabi / Metaphor / Claddagh / Monet)
    float hanabiWorldY_ = 0.0f;
    float hanabiRot_ = 0.0f;
    float hanabiRotVel_ = 0.0f;
    float hanabiChorusWeight_ = 0.0f;
    int hanabiLastPara_ = -1;
    float hanabiTransTimer_ = 1.0f;
    int hanabiTransKind_ = 0; // 0: ascend, 1: flash, 2: bloom
    std::array<float, 6> hanabiBeatBurstAge_{-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    std::array<float, 6> hanabiBeatBurstX_{0.5f, 0.3f, 0.7f, 0.4f, 0.6f, 0.5f};
    std::array<float, 6> hanabiBeatBurstY_{0.3f, 0.35f, 0.32f, 0.25f, 0.28f, 0.4f};
    int hanabiBurstCursor_ = 0;

    float metaphorInvert_ = 0.0f;
    float metaphorFlood_ = 0.0f;
    float metaphorCamZoom_ = 1.0f;
    float metaphorCamRot_ = 0.0f;
    int metaphorLastCutLine_ = -1;

    float claddaghLineOff_ = 0.0f;
    float claddaghLineVel_ = 0.0f;
    bool claddaghPrimed_ = false;

    float monetIntroTimer_ = 0.0f;

    // Phase 3 runtime states (Sonnet / Tempera / Diorama / Nebbia / Machi)
    float sonnetBeatZoom_ = 1.0f;
    float sonnetBeatRot_ = 0.0f;
    float sonnetGlitchAmt_ = 0.0f;
    float sonnetTrebleLift_ = 0.0f;
    float sonnetIconPop_ = 0.0f;

    float temperaInkAge_ = -1.0f;
    float temperaInkX_ = 0.5f;
    float temperaInkY_ = 0.5f;
    float temperaInkStrength_ = 0.0f;

    std::array<float, 6> dioramaRippleAge_{-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    std::array<float, 6> dioramaRippleX_{0.5f, 0.35f, 0.65f, 0.42f, 0.58f, 0.5f};
    std::array<float, 6> dioramaRippleZ_{0.4f, 0.55f, 0.48f, 0.65f, 0.36f, 0.52f};
    std::array<float, 6> dioramaRippleStr_{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    int dioramaRippleCursor_ = 0;

    float nebbiaCursorX_ = 0.5f;
    float nebbiaCursorY_ = 0.48f;
    float nebbiaBreathAge_ = -1.0f;

    float machiScroll_ = 0.0f;
    float machiLampPulse_ = 0.0f;

    // Layer opacity multiplier so nested nvgGlobalAlpha calls compose cleanly during Home<->Stage transitions
    float stageLayerAlpha_ = 1.0f;
    bool pendingLinePrime_ = false;
};

} // namespace folia::app
