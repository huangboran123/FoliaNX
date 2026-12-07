#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace folia {

// Ultra-lightweight, zero-allocation real-time multi-band spectral flux drum & beat tracker.
// Shared identically between foreground AudioDspEngine and headless Atmosphère folia-sys
// (< 80 bytes state, < 10 us per audio block) so beat-reactive visualizers stay locked in sync
// regardless of whether playback runs in foreground or background sysmodule!
class BeatFluxTracker {
public:
    struct Result {
        float kick = 0.0f;
        float snare = 0.0f;
        float hihat = 0.0f;
        float beatImpact = 0.0f;
        float downbeatImpact = 0.0f;
        std::uint32_t beatCount = 0;
    };

    void reset() {
        prevKick_ = prevSnare_ = prevHihat_ = 0.0f;
        avgKickFlux_ = avgSnareFlux_ = avgHihatFlux_ = 0.02f;
        kickEnv_ = snareEnv_ = hihatEnv_ = 0.0f;
        beatEnv_ = downbeatEnv_ = 0.0f;
        kickCooldown_ = snareCooldown_ = hihatCooldown_ = beatCooldown_ = 0.0f;
        beatCount_ = 0;
        barPhase_ = 0;
    }

    // Feed instantaneous normalized [0..1] band energies:
    //   subBass: 40-110 Hz (kick body)
    //   snareBand: 180-1400 Hz (snare crack / percussive body)
    //   hihatBand: 4500-14000 Hz (cymbals / hi-hat shimmer)
    Result update(float subBass, float snareBand, float hihatBand, float dtSec) {
        const float dt = std::clamp(dtSec, 0.002f, 0.25f);
        subBass = std::clamp(subBass, 0.0f, 1.5f);
        snareBand = std::clamp(snareBand, 0.0f, 1.5f);
        hihatBand = std::clamp(hihatBand, 0.0f, 1.5f);

        kickCooldown_ = std::max(0.0f, kickCooldown_ - dt);
        snareCooldown_ = std::max(0.0f, snareCooldown_ - dt);
        hihatCooldown_ = std::max(0.0f, hihatCooldown_ - dt);
        beatCooldown_ = std::max(0.0f, beatCooldown_ - dt);

        // Half-wave rectified positive spectral flux per drum band
        const float kickFlux = std::max(0.0f, subBass - prevKick_);
        const float snareFlux = std::max(0.0f, snareBand - prevSnare_);
        const float hihatFlux = std::max(0.0f, hihatBand - prevHihat_);

        prevKick_ = subBass;
        prevSnare_ = snareBand;
        prevHihat_ = hihatBand;

        // Smooth adaptive baseline flux (tracks quiet intros vs loud choruses cleanly)
        const float alpha = 1.0f - std::exp(-dt * 2.4f);
        avgKickFlux_ = std::max(0.008f, avgKickFlux_ * (1.0f - alpha) + kickFlux * alpha);
        avgSnareFlux_ = std::max(0.008f, avgSnareFlux_ * (1.0f - alpha) + snareFlux * alpha);
        avgHihatFlux_ = std::max(0.006f, avgHihatFlux_ * (1.0f - alpha) + hihatFlux * alpha);

        // Exponential envelope release tuned for punchy 60fps visual response
        kickEnv_ *= std::exp(-dt * 9.5f);
        snareEnv_ *= std::exp(-dt * 11.0f);
        hihatEnv_ *= std::exp(-dt * 14.0f);
        beatEnv_ *= std::exp(-dt * 6.8f);
        downbeatEnv_ *= std::exp(-dt * 4.2f);

        bool kickHit = false;
        float kickStrength = 0.0f;
        if (kickCooldown_ <= 0.0f && subBass > 0.14f && kickFlux > avgKickFlux_ * 1.48f + 0.024f) {
            kickStrength = std::clamp((kickFlux / std::max(0.03f, avgKickFlux_ * 2.4f)) * 0.72f + subBass * 0.42f, 0.35f, 1.0f);
            kickEnv_ = std::max(kickEnv_, kickStrength);
            kickCooldown_ = 0.155f; // max ~380 BPM double-kick guard
            kickHit = true;
        }

        bool snareHit = false;
        float snareStrength = 0.0f;
        if (snareCooldown_ <= 0.0f && snareBand > 0.12f && snareFlux > avgSnareFlux_ * 1.52f + 0.022f) {
            snareStrength = std::clamp((snareFlux / std::max(0.03f, avgSnareFlux_ * 2.5f)) * 0.75f + snareBand * 0.35f, 0.32f, 1.0f);
            snareEnv_ = std::max(snareEnv_, snareStrength);
            snareCooldown_ = 0.125f;
            snareHit = true;
        }

        if (hihatCooldown_ <= 0.0f && hihatBand > 0.08f && hihatFlux > avgHihatFlux_ * 1.42f + 0.016f) {
            const float hhStr = std::clamp((hihatFlux / std::max(0.025f, avgHihatFlux_ * 2.4f)) * 0.75f + hihatBand * 0.35f, 0.25f, 1.0f);
            hihatEnv_ = std::max(hihatEnv_, hhStr);
            hihatCooldown_ = 0.070f;
        }

        // Unified musical beat pulse + 4/4 downbeat accent estimation
        if (beatCooldown_ <= 0.0f && (kickHit || (snareHit && snareStrength > 0.62f))) {
            const float punch = kickHit ? kickStrength : (snareStrength * 0.82f);
            beatEnv_ = std::max(beatEnv_, punch);
            beatCooldown_ = 0.23f; // lock to musical quarter-note pulse (<= ~260 BPM)
            ++beatCount_;
            const bool isBarAccent = (barPhase_ == 0) || (kickHit && kickStrength > 0.88f);
            if (isBarAccent) {
                downbeatEnv_ = std::max(downbeatEnv_, std::clamp(punch * 1.08f, 0.45f, 1.0f));
                barPhase_ = 1;
            } else {
                barPhase_ = (barPhase_ + 1) % 4;
            }
        }

        return Result{kickEnv_, snareEnv_, hihatEnv_, beatEnv_, downbeatEnv_, beatCount_};
    }

private:
    float prevKick_ = 0.0f;
    float prevSnare_ = 0.0f;
    float prevHihat_ = 0.0f;
    float avgKickFlux_ = 0.02f;
    float avgSnareFlux_ = 0.02f;
    float avgHihatFlux_ = 0.02f;

    float kickEnv_ = 0.0f;
    float snareEnv_ = 0.0f;
    float hihatEnv_ = 0.0f;
    float beatEnv_ = 0.0f;
    float downbeatEnv_ = 0.0f;

    float kickCooldown_ = 0.0f;
    float snareCooldown_ = 0.0f;
    float hihatCooldown_ = 0.0f;
    float beatCooldown_ = 0.0f;
    std::uint32_t beatCount_ = 0;
    int barPhase_ = 0;
};

} // namespace folia
