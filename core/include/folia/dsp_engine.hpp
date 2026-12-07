#pragma once

#include "folia/beat_tracker.hpp"
#include "folia/types.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace folia {

// Lock-free SPSC stereo float32 ring buffer between FFmpeg decode thread and audren output thread
class StereoRingBuffer {
public:
    explicit StereoRingBuffer(std::size_t capacityFrames = 65536);

    std::size_t writeFrames(const float* interleavedStereo, std::size_t frames);
    std::size_t readFrames(float* interleavedStereo, std::size_t frames);
    std::size_t availableReadFrames() const;
    std::size_t availableWriteFrames() const;
    void clear();

private:
    std::vector<float> buffer_;
    std::size_t capacityFrames_ = 0;
    std::size_t mask_ = 0;
    std::atomic<std::size_t> readIdx_{0};
    std::atomic<std::size_t> writeIdx_{0};
};

// Real-time 48kHz stereo DSP chain (10-band EQ + Folia vintage vinyl/wow/reverb + 256-pt FFT analyzer)
class AudioDspEngine {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr std::size_t kFftSize = 256;

    AudioDspEngine();

    void setParams(const DspParams& params);
    DspParams getParams() const;
    void resetState();

    // Processes interleaved stereo float samples in-place, updates FFT spectrum, and converts to S16 PCM
    void processAndConvertToInt16(float* stereoFrames, std::int16_t* outInt16, std::size_t frameCount);

    // Thread-safe snapshot of current audio spectrum & energy bands for 60fps UI/Shader rendering
    AudioBands latestBands() const;

private:
    struct Biquad {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;
        float z1L = 0.0f, z2L = 0.0f;
        float z1R = 0.0f, z2R = 0.0f;

        void setPeaking(float freqHz, float gainDb, float q, float sampleRate);
        void reset() { z1L = z2L = z1R = z2R = 0.0f; }
        void process(float& l, float& r);
    };

    struct CombFilter {
        std::vector<float> buf;
        std::size_t idx = 0;
        float feedback = 0.78f;
        float damp = 0.25f;
        float filterStore = 0.0f;

        void init(std::size_t delaySamples, float fb, float dp);
        void clear();
        float process(float in);
    };

    struct AllpassFilter {
        std::vector<float> buf;
        std::size_t idx = 0;
        float feedback = 0.5f;

        void init(std::size_t delaySamples);
        void clear();
        float process(float in);
    };

    void updateEqCoefficients(const DspParams& p);
    void runFftAnalysis(std::size_t processedFrames);

    mutable std::mutex paramMutex_;
    DspParams params_;
    bool eqDirty_ = true;

    std::array<Biquad, 10> eqBands_{};
    std::array<CombFilter, 4> combL_{};
    std::array<CombFilter, 4> combR_{};
    std::array<AllpassFilter, 2> apL_{};
    std::array<AllpassFilter, 2> apR_{};

    // Tape wow/flutter delay line
    static constexpr std::size_t kWowDelayLen = 1024;
    std::array<float, kWowDelayLen * 2> wowBuf_{};
    std::size_t wowWriteIdx_ = 0;
    float wowPhase_ = 0.0f;

    // Vinyl noise PRNG + pink filter state
    std::uint32_t noiseSeed_ = 0x13579BDFu;
    float pinkState_ = 0.0f;

    // FFT analysis accumulation window
    std::array<float, kFftSize> fftRing_{};
    std::array<float, kFftSize> hannWindow_{};
    std::size_t fftPos_ = 0;
    BeatFluxTracker beatTracker_;
    mutable std::mutex bandsMutex_;
    AudioBands bands_{};
};

} // namespace folia
