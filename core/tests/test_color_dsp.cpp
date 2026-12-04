#include "folia/color_extractor.hpp"
#include "folia/dsp_engine.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

int main() {
    // 1. Color extraction from synthetic sunset gradient cover
    std::vector<std::uint8_t> img(64 * 64 * 4, 255);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            std::size_t idx = static_cast<std::size_t>((y * 64 + x) * 4);
            img[idx + 0] = static_cast<std::uint8_t>(220 - y * 2);
            img[idx + 1] = static_cast<std::uint8_t>(80 + x * 2);
            img[idx + 2] = static_cast<std::uint8_t>(160);
            img[idx + 3] = 255;
        }
    }
    auto pal = folia::ColorExtractor::extractFromPixels(img.data(), 64, 64, 4, false);
    assert(pal.orbPrimary.r > 0.1f && pal.backdrop.r <= 0.5f);

    // 2. Ring buffer + DSP FFT processing
    folia::StereoRingBuffer ring(2048);
    std::vector<float> sine(512 * 2);
    for (std::size_t i = 0; i < 512; ++i) {
        float s = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
        sine[i * 2 + 0] = s;
        sine[i * 2 + 1] = s;
    }
    assert(ring.writeFrames(sine.data(), 512) == 512);
    assert(ring.availableReadFrames() == 512);

    std::vector<float> outF(512 * 2);
    std::vector<std::int16_t> outI16(512 * 2);
    assert(ring.readFrames(outF.data(), 512) == 512);

    folia::AudioDspEngine dsp;
    folia::DspParams p;
    p.eqEnabled = true;
    p.vinylNoise = 0.25f;
    p.reverbMix = 0.2f;
    p.tapeWow = 0.15f;
    dsp.setParams(p);
    dsp.processAndConvertToInt16(outF.data(), outI16.data(), 512);
    auto bands = dsp.latestBands();
    assert(bands.peakPower > 0.01f);

    std::cout << "test_color_dsp OK\n";
    return 0;
}
