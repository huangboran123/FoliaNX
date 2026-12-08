#pragma once

#include "folia/types.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace folia::app {

// Upstream 10 optical lighting rigs for Lumiere (chthollyphile/folia-major lumiere/rigs/)
enum class LumiereRigKind : std::uint8_t {
    Astral  = 0, // Diagonal cathedral twin beams + astrolabe lineart + starfall
    Prism   = 1, // High-dispersion RGB prismatic fan beams + crystal triangle lineart
    Caustic = 2, // Aquatic surface caustics + cyan/gold ripple beams
    Wave    = 3, // Concentric interference wave rings + opposing horizon spotlights
    Stage   = 4, // Triple concert truss spotlights + bold beat flares
    Botany  = 5, // Warm dappled sunlight through venetian/leaf gobo + drifting pollen motes
    Zenith  = 6, // Dramatic overhead zenith shaft + wide anamorphic glare
    Optics  = 7, // Intersecting lens focal beams + geometric reticle arcs
    Lattice = 8, // Architectural cross-lattice gobo shadows + drafting frame
    Motes   = 9, // Soft wide twilight cones + rich golden dust motes & bokeh
    Count   = 10,
};

inline const char* lumiereRigCode(LumiereRigKind rig) {
    switch (rig) {
        case LumiereRigKind::Astral:  return "RIG-01 // ASTRAL";
        case LumiereRigKind::Prism:   return "RIG-02 // PRISM";
        case LumiereRigKind::Caustic: return "RIG-03 // CAUSTIC";
        case LumiereRigKind::Wave:    return "RIG-04 // WAVE";
        case LumiereRigKind::Stage:   return "RIG-05 // STAGE";
        case LumiereRigKind::Botany:  return "RIG-06 // BOTANY";
        case LumiereRigKind::Zenith:  return "RIG-07 // ZENITH";
        case LumiereRigKind::Optics:  return "RIG-08 // OPTICS";
        case LumiereRigKind::Lattice: return "RIG-09 // LATTICE";
        case LumiereRigKind::Motes:   return "RIG-10 // MOTES";
        case LumiereRigKind::Count:   break;
    }
    return "RIG-01 // ASTRAL";
}

struct SemanticUnit {
    std::string text;
    double startSec = 0.0;
    double endSec = 0.0;
    bool isKeyword = false;
    bool isCjk = false;
};

// Upstream paragraphStructure.ts 6-class musical paragraph mood & boundary kinds
enum class ParagraphKind : std::uint8_t {
    Breath = 0, // Short/sparse breath pause (<=3.5s or <=3 units)
    Verse  = 1, // Narrative verse baseline
    Lift   = 2, // Pre-chorus / rising energy (>=2 exclamations or >2.5 units/s)
    Chorus = 3, // Peak refrain / repeated hook
    Break  = 4, // Bridge / instrumental break transition
    Outro  = 5, // Closing final paragraph
};

enum class ParagraphBoundary : std::uint8_t {
    SongStart    = 0,
    TimeGap      = 1,
    Metadata     = 2,
    DurationCap  = 3,
    LineCap      = 4,
    Intro        = 5,
    Instrumental = 6,
};

struct ShotDirective {
    float energyLevel = 0.5f;     // [0..1] compiled emotional intensity for camera/bloom/particles
    float cameraZoomBias = 1.0f;  // Target shot framing scale (0.94..1.08)
    int transitionKind = 0;       // 0: softFocus, 1: ascend, 2: flash, 3: cut
    bool beatAccent = false;      // Enable strong beat-triggered optical accents on this shot
};

struct StageCardSpan {
    bool valid = false;
    double startSec = 0.0;
    double endSec = 0.0;
};

struct ParagraphSpan {
    int startLine = 0;
    int endLine = 0; // inclusive
    double startSec = 0.0;
    double endSec = 0.0;
    bool isChorus = false;
    ParagraphKind kind = ParagraphKind::Verse;
    ParagraphBoundary boundary = ParagraphBoundary::SongStart;
    ShotDirective shot{};
    LumiereRigKind lumiereRig = LumiereRigKind::Astral;
};

struct InterludeSpan {
    double startSec = 0.0;
    double endSec = 0.0;
    bool isIntro = false;
    bool isOutro = false;
};

enum class FumeLineRole : std::uint8_t {
    Editorial = 0,
    Hero      = 1,
    PullQuote = 2,
    Caption   = 3,
};

struct FumeLinePlacement {
    int lineIndex = 0;
    int paragraphIndex = 0;
    float worldX = 0.0f;
    float worldY = 0.0f;
    float fontScale = 1.0f;
    int align = 0; // -1: left, 0: center, +1: right
    FumeLineRole role = FumeLineRole::Editorial;
    bool useSerif = true;
    bool startsParagraph = false;
    std::uint32_t stampSeed = 0;
};

struct SongProgram {
    std::string trackKey;
    std::size_t lineCount = 0;
    std::uint32_t songSeed = 0x5F3759DFu;
    double gapThresholdSec = 2.0;
    StageCardSpan introCard{};
    StageCardSpan outroCard{};
    std::vector<ParagraphSpan> paragraphs;
    std::vector<InterludeSpan> interludes;
    std::vector<FumeLinePlacement> fumeLines;
    std::vector<int> lineToParagraph;
    bool valid = false;

    int paragraphForLine(int lineIdx) const;
    const ParagraphSpan* spanForLine(int lineIdx) const;
    const InterludeSpan* activeInterlude(double curSec) const;
    bool isOutroCardActive(double curSec) const;
};

// Deterministic hash helpers (FNV-1a 32-bit + unit float [0..1])
std::uint32_t hashSongSeed(const std::string& key);
std::uint32_t hashMix32(std::uint32_t x);
float hashUnitFloat(std::uint32_t seed, int salt);

// UTF-8 grapheme & CJK semantic segmentation (upstream partita/utils/cjkChunking.ts)
std::vector<std::string> splitUtf8Codepoints(const std::string& text);
std::vector<SemanticUnit> buildCjkSemanticUnits(const LyricLine& line, std::size_t maxUnits = 8);

// Tilt probabilistic 1..4 line splitting (upstream tilt/layout.ts)
std::vector<std::string> splitTiltDisplayLines(const LyricLine& line, std::uint32_t seed);

// Pendolo keyword highlight range [startCp, endCp) in codepoints
void pickPendoloKeywordRange(const LyricLine& line, std::uint32_t seed, int& outStartCp, int& outEndCp);

// Exact upstream lighting & glow envelopes (wordGlow.ts / cadenzaEnvelopes.ts / tilt)
float getClassicGlowEnvelope(float t);
float getCadenzaEnvelope(float t, float timeSec);
float getCharPulseIntensity(float charProgress, float timeSec);

// Compiles whole-song structure: paragraphs, chorus flags, interludes, Lumiere 10 rigs, Fume 2D magazine spread
SongProgram compileSongProgram(const std::string& trackKey, const LyricDocument& doc, double durationSec);

// Collision-avoiding Partita multi-column word slots (normalized around center)
struct PartitaSlot {
    float cx = 0.0f;
    float cy = 0.0f;
    float fontSize = 36.0f;
    float restAngle = 0.0f;
    int columnIndex = 0;
    bool hasCrosshair = false;
};

std::vector<PartitaSlot> computePartitaSlots(
    const std::vector<SemanticUnit>& units,
    float stageW,
    float stageH,
    std::uint32_t seed);

// Collision-avoiding Cadenza constellation fragment slots
struct CadenzaSlot {
    float cx = 0.0f;
    float cy = 0.0f;
    float fontSize = 38.0f;
    float depth = 0.0f;      // 0: hero foreground, 1: midground, 2: distant soft
    float orbitAngle = 0.0f; // radians around focal center
    bool isHero = false;
};

std::vector<CadenzaSlot> computeCadenzaSlots(
    const std::vector<SemanticUnit>& units,
    float stageW,
    float stageH,
    std::uint32_t seed);

// Upstream GlowWord 3-state Framer-Motion spring engine (stiffness=200, damping=20)
enum class KineticPhase : std::uint8_t {
    Waiting = 0,
    Active  = 1,
    Passed  = 2,
};

struct KineticWordState {
    KineticPhase phase = KineticPhase::Waiting;
    float scale = 0.86f;
    float scaleVel = 0.0f;
    float offsetX = 0.0f;
    float offsetXVel = 0.0f;
    float offsetY = 18.0f;
    float offsetYVel = 0.0f;
    float rotationDeg = 0.0f;
    float glowEnvelope = 0.0f;
    float rippleAge = -1.0f; // >= 0 while expanding chorus ring is visible
    float activeElapsed = 0.0f;
};

class KineticWordPool {
public:
    static constexpr int kMaxWords = 12;

    void resetForLine(int lineIndex, int wordCount, std::uint32_t seed);
    void step(
        float dtSec,
        double curSec,
        const std::vector<SemanticUnit>& units,
        bool isChorus,
        float beatImpact);

    int activeLineIndex() const { return lineIndex_; }
    int count() const { return count_; }
    const KineticWordState& at(int idx) const { return states_[static_cast<std::size_t>(idx)]; }

private:
    int lineIndex_ = -1;
    int count_ = 0;
    std::uint32_t seed_ = 0;
    std::array<KineticWordState, kMaxWords> states_{};
};

} // namespace folia::app
