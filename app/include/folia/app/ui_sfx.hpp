#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

namespace folia::app {

// Nintendo Switch Horizon OS / wiliwili inspired UI interaction sound palette.
enum class UiSound : std::uint8_t {
    FocusChange = 0, // SeBtnFocus: crisp tactile woody-glass tick on focus/card movement
    FocusError  = 1, // SeKeyErrorCursor: gentle soft double-thud at list/carousel boundary
    Click       = 2, // SeBtnDecide: bright clean Switch confirm pop-chime
    Back        = 3, // SeFooterDecideFinish: warm descending Switch return tone
    TabSwitch   = 4, // SeNaviDecide: crystalline glass marimba tab/platform switch
    PanelOpen   = 5, // SeUnlockKeyZR: airy rising open chime (panel / popover / grid overview)
    StageEnter  = 6, // Folia x Switch: luminous ascending major-9th harp shimmer into Lyric Stage
    StageExit   = 7, // Folia x Switch: calm descending fifth return to Home
    SliderTick  = 8, // SeSliderTickOver: feather-light micro tick for volume/seek/theme cycle
    Count       = 9,
};

// Zero-dependency 48kHz stereo polyphonic UI SFX synthesizer & real-time mixer.
// Pre-synthesizes smooth anti-clicked Switch-style micro-percussion clips once (~160 KiB RAM)
// and mixes up to 8 concurrent voices directly onto AudioEngine's dedicated audren Voice 1.
class UiSfxMixer {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr std::size_t kSoundCount = static_cast<std::size_t>(UiSound::Count);
    static constexpr std::size_t kMaxVoices = 8;

    UiSfxMixer() {
        synthesizeAll();
    }

    void setEnabled(bool enabled) {
        enabled_.store(enabled, std::memory_order_release);
    }

    bool isEnabled() const {
        return enabled_.load(std::memory_order_acquire);
    }

    void trigger(UiSound sound, float gain = 1.0f) {
        if (!enabled_.load(std::memory_order_acquire)) return;
        const std::size_t idx = static_cast<std::size_t>(sound);
        if (idx >= kSoundCount || clips_[idx].empty()) return;

        const auto now = std::chrono::steady_clock::now();
        const int cooldownMs = cooldownFor(sound);

        std::lock_guard<std::mutex> lock(mutex_);
        if (cooldownMs > 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTrigger_[idx]).count();
            if (elapsed < cooldownMs) return;
        }
        lastTrigger_[idx] = now;

        // Allocate a free voice slot, or steal the oldest playing voice if saturated
        std::size_t slot = 0;
        std::size_t maxPos = 0;
        bool foundFree = false;
        for (std::size_t i = 0; i < kMaxVoices; ++i) {
            if (!voices_[i].active) {
                slot = i;
                foundFree = true;
                break;
            }
            if (voices_[i].framePos >= maxPos) {
                maxPos = voices_[i].framePos;
                slot = i;
            }
        }
        (void)foundFree;

        voices_[slot].soundIdx = idx;
        voices_[slot].framePos = 0;
        voices_[slot].gain = std::clamp(gain, 0.05f, 1.5f) * 0.44f;
        voices_[slot].active = true;
        activeCount_.store(countActiveLocked(), std::memory_order_release);
    }

    bool hasActive() const {
        return activeCount_.load(std::memory_order_acquire) > 0;
    }

    // Mixes up to `frames` stereo int16 frames directly into `outInterleavedS16`.
    // Returns true if any active voice contributed audio.
    bool renderInt16(std::int16_t* outInterleavedS16, std::size_t frames) {
        if (!outInterleavedS16 || frames == 0) return false;
        if (!hasActive()) {
            std::fill_n(outInterleavedS16, frames * 2, std::int16_t{0});
            return false;
        }

        if (mixBuf_.size() < frames * 2) {
            mixBuf_.resize(frames * 2, 0.0f);
        }
        std::fill_n(mixBuf_.data(), frames * 2, 0.0f);

        bool contributed = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto& v : voices_) {
                if (!v.active) continue;
                const auto& clip = clips_[v.soundIdx];
                const std::size_t clipFrames = clip.size() / 2;
                if (v.framePos >= clipFrames) {
                    v.active = false;
                    continue;
                }
                const std::size_t n = std::min(frames, clipFrames - v.framePos);
                const float g = v.gain;
                const float* src = clip.data() + v.framePos * 2;
                for (std::size_t i = 0; i < n; ++i) {
                    mixBuf_[i * 2 + 0] += src[i * 2 + 0] * g;
                    mixBuf_[i * 2 + 1] += src[i * 2 + 1] * g;
                }
                v.framePos += n;
                contributed = true;
                if (v.framePos >= clipFrames) {
                    v.active = false;
                }
            }
            activeCount_.store(countActiveLocked(), std::memory_order_release);
        }

        for (std::size_t i = 0; i < frames * 2; ++i) {
            // Soft tanh limiter keeps overlapping clicks silky and clipping-free
            const float s = std::tanh(mixBuf_[i]);
            const float scaled = std::clamp(s * 32767.0f, -32767.0f, 32767.0f);
            outInterleavedS16[i] = static_cast<std::int16_t>(scaled);
        }
        return contributed;
    }

private:
    struct Voice {
        std::size_t soundIdx = 0;
        std::size_t framePos = 0;
        float gain = 0.44f;
        bool active = false;
    };

    static constexpr float kPi = 3.14159265358979323846f;
    static constexpr float kTwoPi = kPi * 2.0f;

    static int cooldownFor(UiSound s) {
        switch (s) {
            case UiSound::FocusChange: return 34;
            case UiSound::SliderTick:  return 40;
            case UiSound::FocusError:  return 95;
            default:                   return 20;
        }
    }

    int countActiveLocked() const {
        int c = 0;
        for (const auto& v : voices_) {
            if (v.active) ++c;
        }
        return c;
    }

    static void addTone(
        std::vector<float>& buf,
        float startSec,
        float durSec,
        float fStart,
        float fEnd,
        float amp,
        float overtoneRatio,
        float overtoneAmp,
        float decayRate,
        float pan = 0.0f) {
        const std::size_t totalFrames = buf.size() / 2;
        const std::size_t startFrame = static_cast<std::size_t>(std::max(0.0f, startSec) * kSampleRate);
        const std::size_t lenFrames = static_cast<std::size_t>(std::max(0.002f, durSec) * kSampleRate);
        const float gainL = std::cos((pan + 1.0f) * 0.25f * kPi);
        const float gainR = std::sin((pan + 1.0f) * 0.25f * kPi);

        double phase1 = 0.0;
        double phase2 = 0.0;
        const double invSr = 1.0 / static_cast<double>(kSampleRate);

        for (std::size_t i = 0; i < lenFrames; ++i) {
            const std::size_t outIdx = startFrame + i;
            if (outIdx >= totalFrames) break;

            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = static_cast<float>(i) / static_cast<float>(std::max<std::size_t>(1, lenFrames - 1));

            // Exponential pitch glide for organic Switch wood/glass transient feel
            const float glide = 1.0f - std::exp(-u * 5.2f);
            const float freq = fStart + (fEnd - fStart) * glide;
            phase1 += static_cast<double>(kTwoPi) * static_cast<double>(freq) * invSr;
            phase2 += static_cast<double>(kTwoPi) * static_cast<double>(freq * overtoneRatio) * invSr;

            // Smooth 1.8ms cosine attack + exponential decay + smooth 4ms cosine tail to exact zero
            const float atk = std::min(1.0f, t / 0.0018f);
            const float attackEnv = 0.5f - 0.5f * std::cos(atk * kPi);
            const float tailStart = std::max(0.0f, durSec - 0.005f);
            float tailEnv = 1.0f;
            if (t > tailStart) {
                const float tu = std::clamp((t - tailStart) / std::max(0.001f, durSec - tailStart), 0.0f, 1.0f);
                tailEnv = 0.5f + 0.5f * std::cos(tu * kPi);
            }
            const float decayEnv = std::exp(-t * decayRate);
            const float env = attackEnv * decayEnv * tailEnv;

            const float sample = (static_cast<float>(std::sin(phase1)) +
                                  overtoneAmp * static_cast<float>(std::sin(phase2)) * std::exp(-t * decayRate * 1.4f)) *
                                 amp * env;

            buf[outIdx * 2 + 0] += sample * gainL;
            buf[outIdx * 2 + 1] += sample * gainR;
        }
    }

    static std::vector<float> makeClip(float totalSec) {
        const std::size_t frames = static_cast<std::size_t>(std::ceil(totalSec * kSampleRate));
        return std::vector<float>(frames * 2, 0.0f);
    }

    void synthesizeAll() {
        // 1. FocusChange (SeBtnFocus): ultra-crisp 34ms Switch wooden-glass micro-tick
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::FocusChange)] = makeClip(0.036f);
            addTone(b, 0.000f, 0.032f, 960.0f, 680.0f, 0.42f, 2.0f, 0.18f, 92.0f, 0.0f);
            addTone(b, 0.000f, 0.016f, 2150.0f, 1650.0f, 0.14f, 1.5f, 0.08f, 180.0f, 0.06f);
        }

        // 2. FocusError (SeKeyErrorCursor): soft warm low double-thud
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::FocusError)] = makeClip(0.092f);
            addTone(b, 0.000f, 0.042f, 250.0f, 185.0f, 0.48f, 1.5f, 0.12f, 68.0f, -0.05f);
            addTone(b, 0.036f, 0.050f, 205.0f, 155.0f, 0.42f, 1.5f, 0.10f, 62.0f,  0.05f);
        }

        // 3. Click (SeBtnDecide): iconic Switch bright F5 -> C6 confirm pop-chime
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::Click)] = makeClip(0.088f);
            addTone(b, 0.000f, 0.030f, 698.46f, 987.77f, 0.44f, 2.0f, 0.22f, 88.0f, -0.06f);
            addTone(b, 0.014f, 0.070f, 1046.50f, 1046.50f, 0.48f, 2.0f, 0.20f, 44.0f, 0.06f);
        }

        // 4. Back (SeFooterDecideFinish): gentle warm descending G5 -> B4 Switch return bloop
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::Back)] = makeClip(0.095f);
            addTone(b, 0.000f, 0.038f, 783.99f, 587.33f, 0.40f, 2.0f, 0.14f, 72.0f, 0.05f);
            addTone(b, 0.018f, 0.074f, 523.25f, 440.00f, 0.44f, 1.5f, 0.10f, 42.0f, -0.05f);
        }

        // 5. TabSwitch (SeNaviDecide): bright glass marimba A5 -> E6 navigation click
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::TabSwitch)] = makeClip(0.072f);
            addTone(b, 0.000f, 0.028f, 880.00f, 1174.66f, 0.38f, 2.0f, 0.24f, 96.0f, -0.08f);
            addTone(b, 0.010f, 0.058f, 1318.51f, 1318.51f, 0.36f, 1.5f, 0.14f, 52.0f, 0.08f);
        }

        // 6. PanelOpen (SeUnlockKeyZR): crisp ascending D5 -> A5 opening chime
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::PanelOpen)] = makeClip(0.096f);
            addTone(b, 0.000f, 0.042f, 587.33f, 659.25f, 0.38f, 2.0f, 0.16f, 58.0f, -0.10f);
            addTone(b, 0.018f, 0.074f, 880.00f, 932.33f, 0.42f, 2.0f, 0.18f, 38.0f,  0.10f);
        }

        // 7. StageEnter: airy stereo ascending C5 + G5 + D6 major-9th Folia spotlight shimmer
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::StageEnter)] = makeClip(0.210f);
            addTone(b, 0.000f, 0.140f, 523.25f, 523.25f, 0.34f, 2.0f, 0.18f, 24.0f, -0.22f);
            addTone(b, 0.022f, 0.155f, 783.99f, 783.99f, 0.34f, 2.0f, 0.16f, 22.0f,  0.00f);
            addTone(b, 0.046f, 0.160f, 1174.66f, 1174.66f, 0.30f, 1.5f, 0.12f, 20.0f, 0.22f);
        }

        // 8. StageExit: calm descending G5 -> C5 velvety curtain return
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::StageExit)] = makeClip(0.150f);
            addTone(b, 0.000f, 0.085f, 783.99f, 659.25f, 0.34f, 2.0f, 0.12f, 34.0f,  0.16f);
            addTone(b, 0.026f, 0.120f, 523.25f, 493.88f, 0.36f, 2.0f, 0.10f, 26.0f, -0.16f);
        }

        // 9. SliderTick (SeSliderTickOver): feather-light precision 20ms watchmaker tick
        {
            auto& b = clips_[static_cast<std::size_t>(UiSound::SliderTick)] = makeClip(0.024f);
            addTone(b, 0.000f, 0.020f, 1520.0f, 1280.0f, 0.28f, 2.0f, 0.14f, 145.0f, 0.0f);
        }
    }

    std::array<std::vector<float>, kSoundCount> clips_{};
    std::array<std::chrono::steady_clock::time_point, kSoundCount> lastTrigger_{};
    std::array<Voice, kMaxVoices> voices_{};
    std::vector<float> mixBuf_;
    std::atomic<bool> enabled_{true};
    std::atomic<int> activeCount_{0};
    mutable std::mutex mutex_;
};

} // namespace folia::app
