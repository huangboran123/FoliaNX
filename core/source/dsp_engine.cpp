#include "folia/dsp_engine.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>

namespace folia {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr std::array<float, 10> kEqFreqsHz = {
    31.0f, 62.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

std::size_t nextPow2(std::size_t v) {
    std::size_t p = 1;
    while (p < v) p <<= 1u;
    return p;
}

void radix2Fft(std::vector<std::complex<float>>& a) {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1u;
        for (; j & bit; bit >>= 1u) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1u) {
        float ang = -2.0f * kPi / static_cast<float>(len);
        std::complex<float> wlen(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (std::size_t j = 0; j < len / 2; ++j) {
                auto u = a[i + j];
                auto v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

} // namespace

StereoRingBuffer::StereoRingBuffer(std::size_t capacityFrames) {
    capacityFrames_ = nextPow2(std::max<std::size_t>(1024, capacityFrames));
    mask_ = capacityFrames_ - 1;
    buffer_.assign(capacityFrames_ * 2, 0.0f);
}

std::size_t StereoRingBuffer::availableReadFrames() const {
    return writeIdx_.load(std::memory_order_acquire) - readIdx_.load(std::memory_order_relaxed);
}

std::size_t StereoRingBuffer::availableWriteFrames() const {
    return capacityFrames_ - availableReadFrames();
}

void StereoRingBuffer::clear() {
    readIdx_.store(0, std::memory_order_release);
    writeIdx_.store(0, std::memory_order_release);
}

std::size_t StereoRingBuffer::writeFrames(const float* interleavedStereo, std::size_t frames) {
    if (!interleavedStereo || frames == 0) return 0;
    const std::size_t w = writeIdx_.load(std::memory_order_relaxed);
    const std::size_t r = readIdx_.load(std::memory_order_acquire);
    const std::size_t freeFrames = capacityFrames_ - (w - r);
    const std::size_t toWrite = std::min(frames, freeFrames);
    if (toWrite == 0) return 0;

    const std::size_t startSlot = w & mask_;
    const std::size_t firstPart = std::min(toWrite, capacityFrames_ - startSlot);
    std::memcpy(&buffer_[startSlot * 2], interleavedStereo, firstPart * 2 * sizeof(float));
    if (toWrite > firstPart) {
        std::memcpy(&buffer_[0], interleavedStereo + firstPart * 2, (toWrite - firstPart) * 2 * sizeof(float));
    }
    writeIdx_.store(w + toWrite, std::memory_order_release);
    return toWrite;
}

std::size_t StereoRingBuffer::readFrames(float* interleavedStereo, std::size_t frames) {
    if (!interleavedStereo || frames == 0) return 0;
    const std::size_t r = readIdx_.load(std::memory_order_relaxed);
    const std::size_t w = writeIdx_.load(std::memory_order_acquire);
    const std::size_t avail = w - r;
    const std::size_t toRead = std::min(frames, avail);
    if (toRead == 0) return 0;

    const std::size_t startSlot = r & mask_;
    const std::size_t firstPart = std::min(toRead, capacityFrames_ - startSlot);
    std::memcpy(interleavedStereo, &buffer_[startSlot * 2], firstPart * 2 * sizeof(float));
    if (toRead > firstPart) {
        std::memcpy(interleavedStereo + firstPart * 2, &buffer_[0], (toRead - firstPart) * 2 * sizeof(float));
    }
    readIdx_.store(r + toRead, std::memory_order_release);
    return toRead;
}

void AudioDspEngine::Biquad::setPeaking(float freqHz, float gainDb, float q, float sampleRate) {
    const float A = std::pow(10.0f, gainDb / 40.0f);
    const float omega = 2.0f * kPi * freqHz / sampleRate;
    const float sn = std::sin(omega);
    const float cs = std::cos(omega);
    const float alpha = sn / (2.0f * q);

    const float nb0 = 1.0f + alpha * A;
    const float nb1 = -2.0f * cs;
    const float nb2 = 1.0f - alpha * A;
    const float na0 = 1.0f + alpha / A;
    const float na1 = -2.0f * cs;
    const float na2 = 1.0f - alpha / A;

    const float invA0 = 1.0f / na0;
    b0 = nb0 * invA0;
    b1 = nb1 * invA0;
    b2 = nb2 * invA0;
    a1 = na1 * invA0;
    a2 = na2 * invA0;
}

void AudioDspEngine::Biquad::process(float& l, float& r) {
    float outL = b0 * l + z1L;
    z1L = b1 * l - a1 * outL + z2L;
    z2L = b2 * l - a2 * outL;
    l = outL;

    float outR = b0 * r + z1R;
    z1R = b1 * r - a1 * outR + z2R;
    z2R = b2 * r - a2 * outR;
    r = outR;
}

void AudioDspEngine::CombFilter::init(std::size_t delaySamples, float fb, float dp) {
    buf.assign(delaySamples, 0.0f);
    idx = 0;
    feedback = fb;
    damp = dp;
    filterStore = 0.0f;
}

void AudioDspEngine::CombFilter::clear() {
    std::fill(buf.begin(), buf.end(), 0.0f);
    idx = 0;
    filterStore = 0.0f;
}

float AudioDspEngine::CombFilter::process(float in) {
    float out = buf[idx];
    filterStore = out * (1.0f - damp) + filterStore * damp;
    buf[idx] = in + filterStore * feedback;
    if (++idx >= buf.size()) idx = 0;
    return out;
}

void AudioDspEngine::AllpassFilter::init(std::size_t delaySamples) {
    buf.assign(delaySamples, 0.0f);
    idx = 0;
}

void AudioDspEngine::AllpassFilter::clear() {
    std::fill(buf.begin(), buf.end(), 0.0f);
    idx = 0;
}

float AudioDspEngine::AllpassFilter::process(float in) {
    float bufOut = buf[idx];
    float out = -in + bufOut;
    buf[idx] = in + bufOut * feedback;
    if (++idx >= buf.size()) idx = 0;
    return out;
}

AudioDspEngine::AudioDspEngine() {
    // Classic Freeverb-inspired prime delay lengths scaled for 48kHz
    constexpr std::array<std::size_t, 4> kCombDelays = {1217, 1361, 1487, 1613};
    constexpr std::array<std::size_t, 2> kApDelays = {241, 607};
    for (std::size_t i = 0; i < 4; ++i) {
        combL_[i].init(kCombDelays[i], 0.80f, 0.28f);
        combR_[i].init(kCombDelays[i] + 23, 0.80f, 0.28f);
    }
    for (std::size_t i = 0; i < 2; ++i) {
        apL_[i].init(kApDelays[i]);
        apR_[i].init(kApDelays[i] + 19);
    }
    for (std::size_t i = 0; i < kFftSize; ++i) {
        hannWindow_[i] = 0.5f * (1.0f - std::cos(2.0f * kPi * static_cast<float>(i) / static_cast<float>(kFftSize - 1)));
    }
    updateEqCoefficients(params_);
}

void AudioDspEngine::setParams(const DspParams& params) {
    std::lock_guard<std::mutex> lock(paramMutex_);
    params_ = params;
    eqDirty_ = true;
}

DspParams AudioDspEngine::getParams() const {
    std::lock_guard<std::mutex> lock(paramMutex_);
    return params_;
}

void AudioDspEngine::resetState() {
    for (auto& b : eqBands_) b.reset();
    for (auto& c : combL_) c.clear();
    for (auto& c : combR_) c.clear();
    for (auto& a : apL_) a.clear();
    for (auto& a : apR_) a.clear();
    wowBuf_.fill(0.0f);
    wowWriteIdx_ = 0;
    fftRing_.fill(0.0f);
    fftPos_ = 0;
    beatTracker_.reset();
    std::lock_guard<std::mutex> lock(bandsMutex_);
    bands_ = AudioBands{};
}

void AudioDspEngine::updateEqCoefficients(const DspParams& p) {
    for (std::size_t i = 0; i < eqBands_.size(); ++i) {
        float db = std::clamp(p.eqBandsDb[i], -12.0f, 12.0f);
        eqBands_[i].setPeaking(kEqFreqsHz[i], db, 1.41f, static_cast<float>(kSampleRate));
    }
}

void AudioDspEngine::runFftAnalysis(std::size_t processedFrames) {
    std::vector<std::complex<float>> spectrum(kFftSize);
    for (std::size_t i = 0; i < kFftSize; ++i) {
        std::size_t idx = (fftPos_ + i) % kFftSize;
        spectrum[i] = std::complex<float>(fftRing_[idx] * hannWindow_[i], 0.0f);
    }
    radix2Fft(spectrum);

    constexpr std::size_t half = kFftSize / 2;
    std::array<float, AudioBands::kSpectrumBins> newBins{};
    float bassSum = 0.0f, midSum = 0.0f, trebleSum = 0.0f;
    int bassCnt = 0, midCnt = 0, trebleCnt = 0;

    for (std::size_t b = 0; b < AudioBands::kSpectrumBins; ++b) {
        float t0 = static_cast<float>(b) / static_cast<float>(AudioBands::kSpectrumBins);
        float t1 = static_cast<float>(b + 1) / static_cast<float>(AudioBands::kSpectrumBins);
        std::size_t k0 = std::max<std::size_t>(1, static_cast<std::size_t>(std::pow(static_cast<float>(half - 1), t0)));
        std::size_t k1 = std::min<std::size_t>(half - 1, std::max(k0 + 1, static_cast<std::size_t>(std::pow(static_cast<float>(half - 1), t1))));

        float magSum = 0.0f;
        for (std::size_t k = k0; k < k1; ++k) {
            magSum += std::abs(spectrum[k]);
        }
        float avgMag = magSum / static_cast<float>(std::max<std::size_t>(1, k1 - k0));
        float norm = std::clamp(std::log1p(avgMag * 0.65f) / 3.4f, 0.0f, 1.0f);
        newBins[b] = norm;

        if (b < 6) { bassSum += norm; ++bassCnt; }
        else if (b < 18) { midSum += norm; ++midCnt; }
        else { trebleSum += norm; ++trebleCnt; }
    }

    const float bass = bassCnt > 0 ? bassSum / static_cast<float>(bassCnt) : 0.0f;
    const float mid = midCnt > 0 ? midSum / static_cast<float>(midCnt) : 0.0f;
    const float treble = trebleCnt > 0 ? trebleSum / static_cast<float>(trebleCnt) : 0.0f;
    const float power = std::clamp(bass * 0.5f + mid * 0.35f + treble * 0.15f, 0.0f, 1.0f);

    // Real-time drum spectral-flux tracking (48kHz / 256pt -> ~187.5 Hz/bin)
    // Bin 1: sub-bass kick body, Bins 2-8: snare crack, Bins 24-75: hi-hat shimmer
    const float subKick = std::clamp(std::log1p((std::abs(spectrum[1]) + std::abs(spectrum[2]) * 0.45f) * 0.55f) / 3.2f, 0.0f, 1.0f);
    float snareMag = 0.0f;
    for (std::size_t k = 2; k <= 9; ++k) snareMag += std::abs(spectrum[k]);
    const float snareRaw = std::clamp(std::log1p((snareMag / 8.0f) * 0.65f) / 3.1f, 0.0f, 1.0f);
    float hhMag = 0.0f;
    for (std::size_t k = 24; k <= 76 && k < half; ++k) hhMag += std::abs(spectrum[k]);
    const float hhRaw = std::clamp(std::log1p((hhMag / 53.0f) * 0.90f) / 2.8f, 0.0f, 1.0f);
    // Bins 2-16 (~375-3000 Hz): vocal formant presence envelope
    float vocalMag = 0.0f;
    for (std::size_t k = 2; k <= 16 && k < half; ++k) vocalMag += std::abs(spectrum[k]);
    const float vocalRaw = std::clamp(std::log1p((vocalMag / 15.0f) * 0.72f) / 3.0f, 0.0f, 1.0f);
    const float dtSec = static_cast<float>(processedFrames) / static_cast<float>(kSampleRate);
    const auto beat = beatTracker_.update(subKick, snareRaw, hhRaw, dtSec, vocalRaw);

    std::lock_guard<std::mutex> lock(bandsMutex_);
    for (std::size_t b = 0; b < AudioBands::kSpectrumBins; ++b) {
        float prev = bands_.bins[b];
        bands_.bins[b] = newBins[b] > prev ? (prev * 0.45f + newBins[b] * 0.55f) : (prev * 0.82f + newBins[b] * 0.18f);
    }
    bands_.bass = bands_.bass * 0.68f + bass * 0.32f;
    bands_.mid = bands_.mid * 0.72f + mid * 0.28f;
    bands_.treble = bands_.treble * 0.75f + treble * 0.25f;
    bands_.peakPower = bands_.peakPower * 0.70f + power * 0.30f;
    bands_.kickEnergy = beat.kick;
    bands_.snareEnergy = beat.snare;
    bands_.hihatEnergy = beat.hihat;
    bands_.beatImpact = beat.beatImpact;
    bands_.downbeatImpact = beat.downbeatImpact;
    bands_.vocalEnergy = beat.vocal;
    bands_.bpm = beat.bpm;
    bands_.beatPhase = beat.beatPhase;
    bands_.barBeatIndex = beat.barBeatIndex;
    bands_.beatCount = beat.beatCount;
}

void AudioDspEngine::processAndConvertToInt16(float* stereoFrames, std::int16_t* outInt16, std::size_t frameCount) {
    DspParams p;
    {
        std::lock_guard<std::mutex> lock(paramMutex_);
        p = params_;
        if (eqDirty_) {
            updateEqCoefficients(p);
            eqDirty_ = false;
        }
    }

    const float masterGain = std::clamp(p.volume, 0.0f, 1.25f);
    const float reverbWet = std::clamp(p.reverbMix, 0.0f, 0.85f);
    const float vinylAmt = std::clamp(p.vinylNoise, 0.0f, 1.0f);
    const float wowAmt = std::clamp(p.tapeWow, 0.0f, 1.0f);

    for (std::size_t i = 0; i < frameCount; ++i) {
        float l = stereoFrames[i * 2 + 0];
        float r = stereoFrames[i * 2 + 1];

        // 1. 10-band EQ
        if (p.eqEnabled) {
            for (auto& band : eqBands_) band.process(l, r);
        }

        // 2. Vintage tape wow/flutter micro-delay modulation
        if (wowAmt > 0.005f) {
            wowBuf_[wowWriteIdx_ * 2 + 0] = l;
            wowBuf_[wowWriteIdx_ * 2 + 1] = r;
            wowPhase_ += 2.0f * kPi * 0.65f / static_cast<float>(kSampleRate);
            if (wowPhase_ > 2.0f * kPi) wowPhase_ -= 2.0f * kPi;
            float delay = 96.0f + (std::sin(wowPhase_) * 42.0f + std::sin(wowPhase_ * 4.7f) * 8.0f) * wowAmt;
            float readPos = static_cast<float>(wowWriteIdx_) - delay;
            while (readPos < 0.0f) readPos += static_cast<float>(kWowDelayLen);
            std::size_t idx0 = static_cast<std::size_t>(readPos) % kWowDelayLen;
            std::size_t idx1 = (idx0 + 1) % kWowDelayLen;
            float frac = readPos - std::floor(readPos);
            l = wowBuf_[idx0 * 2 + 0] * (1.0f - frac) + wowBuf_[idx1 * 2 + 0] * frac;
            r = wowBuf_[idx0 * 2 + 1] * (1.0f - frac) + wowBuf_[idx1 * 2 + 1] * frac;
            wowWriteIdx_ = (wowWriteIdx_ + 1) % kWowDelayLen;
        }

        // 3. Lightweight stereo hall reverb
        if (reverbWet > 0.005f) {
            float monoIn = (l + r) * 0.25f;
            float wetL = 0.0f, wetR = 0.0f;
            for (std::size_t c = 0; c < 4; ++c) {
                wetL += combL_[c].process(monoIn);
                wetR += combR_[c].process(monoIn);
            }
            for (std::size_t a = 0; a < 2; ++a) {
                wetL = apL_[a].process(wetL);
                wetR = apR_[a].process(wetR);
            }
            l = l * (1.0f - reverbWet * 0.45f) + wetL * reverbWet * 0.35f;
            r = r * (1.0f - reverbWet * 0.45f) + wetR * reverbWet * 0.35f;
        }

        // 4. Folia vinyl dust hiss + occasional gentle crackle
        if (vinylAmt > 0.005f) {
            noiseSeed_ = noiseSeed_ * 1664525u + 1013904223u;
            float white = (static_cast<float>(noiseSeed_ >> 8u) / 8388608.0f) - 1.0f;
            pinkState_ = pinkState_ * 0.92f + white * 0.08f;
            float crackle = ((noiseSeed_ & 0xFFFFu) == 0x0042u) ? (white * 0.14f) : 0.0f;
            float vinyl = (pinkState_ * 0.018f + crackle) * vinylAmt;
            l += vinyl;
            r += vinyl * 0.95f;
        }

        // 5. Feed mono tap into FFT ring before soft limiting
        fftRing_[fftPos_] = (l + r) * 0.5f;
        fftPos_ = (fftPos_ + 1) % kFftSize;

        // 6. Master gain + soft clip headroom
        l = std::tanh(l * masterGain);
        r = std::tanh(r * masterGain);
        stereoFrames[i * 2 + 0] = l;
        stereoFrames[i * 2 + 1] = r;

        if (outInt16) {
            outInt16[i * 2 + 0] = static_cast<std::int16_t>(std::clamp(l * 32767.0f, -32768.0f, 32767.0f));
            outInt16[i * 2 + 1] = static_cast<std::int16_t>(std::clamp(r * 32767.0f, -32768.0f, 32767.0f));
        }
    }

    if (frameCount >= 64) {
        runFftAnalysis(frameCount);
    }
}

AudioBands AudioDspEngine::latestBands() const {
    std::lock_guard<std::mutex> lock(bandsMutex_);
    return bands_;
}

} // namespace folia
