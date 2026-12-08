#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace folia {

// Ultra-lightweight, zero-allocation real-time multi-band spectral flux drum,
// phase-locked BPM clock & vocal presence tracker.
// Shared identically between foreground AudioDspEngine and headless Atmosphère folia-sys
// (< 160 bytes state, < 12 us per audio block) so beat-reactive visualizers stay locked in sync
// regardless of whether playback runs in foreground or background sysmodule!
class BeatFluxTracker {
public:
    struct Result {
        float kick = 0.0f;
        float snare = 0.0f;
        float hihat = 0.0f;
        float beatImpact = 0.0f;
        float downbeatImpact = 0.0f;
        float vocal = 0.0f;
        float bpm = 120.0f;
        float beatPhase = 0.0f;
        std::uint8_t barBeatIndex = 0;
        std::uint32_t beatCount = 0;
    };

    void reset() {
        prevKick_ = prevSnare_ = prevHihat_ = 0.0f;
        avgKickFlux_ = avgSnareFlux_ = avgHihatFlux_ = 0.02f;
        kickEnv_ = snareEnv_ = hihatEnv_ = 0.0f;
        beatEnv_ = downbeatEnv_ = vocalEnv_ = 0.0f;
        kickCooldown_ = snareCooldown_ = hihatCooldown_ = beatCooldown_ = 0.0f;
        sinceLastBeatSec_ = 0.0f;
        bpm_ = 120.0f;
        beatPhase_ = 0.0f;
        ioiRing_.fill(0.5f);
        ioiCount_ = 0;
        ioiCursor_ = 0;
        beatCount_ = 0;
        barPhase_ = 0;
    }

    // Feed instantaneous normalized [0..1] band energies:
    //   subBass: 40-110 Hz (kick body)
    //   snareBand: 180-1400 Hz (snare crack / percussive body)
    //   hihatBand: 4500-14000 Hz (cymbals / hi-hat shimmer)
    //   dtSec: elapsed block time in seconds
    //   vocalBand: optional 350-3000 Hz vocal formant energy (defaults to snareBand blend)
    Result update(float subBass, float snareBand, float hihatBand, float dtSec, float vocalBand = -1.0f) {
        const float dt = std::clamp(dtSec, 0.002f, 0.25f);
        subBass = std::clamp(subBass, 0.0f, 1.5f);
        snareBand = std::clamp(snareBand, 0.0f, 1.5f);
        hihatBand = std::clamp(hihatBand, 0.0f, 1.5f);
        const float vIn = (vocalBand >= 0.0f) ? std::clamp(vocalBand, 0.0f, 1.5f) : snareBand;

        kickCooldown_ = std::max(0.0f, kickCooldown_ - dt);
        snareCooldown_ = std::max(0.0f, snareCooldown_ - dt);
        hihatCooldown_ = std::max(0.0f, hihatCooldown_ - dt);
        beatCooldown_ = std::max(0.0f, beatCooldown_ - dt);
        sinceLastBeatSec_ = std::min(4.0f, sinceLastBeatSec_ + dt);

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

        // Vocal presence envelope (fast attack, smooth lyric-syllable hold)
        const float vRate = (vIn > vocalEnv_) ? 16.0f : 5.5f;
        vocalEnv_ += (std::clamp(vIn, 0.0f, 1.0f) - vocalEnv_) * (1.0f - std::exp(-dt * vRate));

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

        // Advance phase-locked continuous musical beat clock [0..1)
        const float beatPeriod = 60.0f / std::clamp(bpm_, 68.0f, 180.0f);
        beatPhase_ += dt / beatPeriod;
        while (beatPhase_ >= 1.0f) {
            beatPhase_ -= 1.0f;
        }

        // Unified musical beat pulse + IOI median BPM estimator + 4/4 downbeat accent
        if (beatCooldown_ <= 0.0f && (kickHit || (snareHit && snareStrength > 0.62f))) {
            const float punch = kickHit ? kickStrength : (snareStrength * 0.82f);
            beatEnv_ = std::max(beatEnv_, punch);
            beatCooldown_ = 0.23f; // lock to musical quarter-note pulse (<= ~260 BPM)
            ++beatCount_;

            // Update rolling IOI tempo ring (fold octaves into [68..180] BPM)
            if (sinceLastBeatSec_ >= 0.24f && sinceLastBeatSec_ <= 1.80f) {
                float instBpm = 60.0f / sinceLastBeatSec_;
                while (instBpm < 68.0f) instBpm *= 2.0f;
                while (instBpm > 180.0f) instBpm *= 0.5f;
                const float normIoi = 60.0f / instBpm;
                ioiRing_[ioiCursor_] = normIoi;
                ioiCursor_ = (ioiCursor_ + 1) % kIoiWindow;
                if (ioiCount_ < kIoiWindow) ++ioiCount_;

                if (ioiCount_ >= 3) {
                    std::array<float, kIoiWindow> sorted{};
                    for (std::size_t i = 0; i < ioiCount_; ++i) sorted[i] = ioiRing_[i];
                    std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(ioiCount_));
                    const float medIoi = sorted[ioiCount_ / 2];
                    const float targetBpm = std::clamp(60.0f / std::max(0.28f, medIoi), 68.0f, 180.0f);
                    bpm_ += (targetBpm - bpm_) * 0.22f;
                }
            }
            sinceLastBeatSec_ = 0.0f;

            // Gentle PLL phase pull toward 0.0 on detected musical onset
            const float phaseErr = (beatPhase_ > 0.5f) ? (1.0f - beatPhase_) : -beatPhase_;
            beatPhase_ += phaseErr * 0.45f;
            if (beatPhase_ < 0.0f) beatPhase_ += 1.0f;
            if (beatPhase_ >= 1.0f) beatPhase_ -= 1.0f;

            const bool isBarAccent = (barPhase_ == 0) || (kickHit && kickStrength > 0.88f);
            if (isBarAccent) {
                downbeatEnv_ = std::max(downbeatEnv_, std::clamp(punch * 1.08f, 0.45f, 1.0f));
                barPhase_ = 1;
            } else {
                barPhase_ = (barPhase_ + 1) % 4;
            }
        }

        const std::uint8_t curBarBeat = static_cast<std::uint8_t>((barPhase_ + 3) % 4);
        return Result{
            kickEnv_, snareEnv_, hihatEnv_, beatEnv_, downbeatEnv_,
            vocalEnv_, bpm_, beatPhase_, curBarBeat, beatCount_
        };
    }

private:
    static constexpr std::size_t kIoiWindow = 8;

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
    float vocalEnv_ = 0.0f;

    float kickCooldown_ = 0.0f;
    float snareCooldown_ = 0.0f;
    float hihatCooldown_ = 0.0f;
    float beatCooldown_ = 0.0f;

    float sinceLastBeatSec_ = 0.0f;
    float bpm_ = 120.0f;
    float beatPhase_ = 0.0f;
    std::array<float, kIoiWindow> ioiRing_{0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
    std::size_t ioiCount_ = 0;
    std::size_t ioiCursor_ = 0;

    std::uint32_t beatCount_ = 0;
    int barPhase_ = 0;
};

} // namespace folia
