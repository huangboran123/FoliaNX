#pragma once

#include <nanovg.h>
#include <qrcodegen.h>

#include <cstdint>
#include <string>
#include <vector>

namespace folia::app {

// Renders a crisp QR code into a NanoVG RGBA image handle (with 4-module white quiet zone)
inline int createQrCodeNvgImage(NVGcontext* vg, const std::string& text, int modulePixels = 6) {
    if (!vg || text.empty()) return 0;

    std::uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
    std::uint8_t temp[qrcodegen_BUFFER_LEN_MAX];
    bool ok = qrcodegen_encodeText(
        text.c_str(), temp, qr,
        qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
        qrcodegen_Mask_AUTO, true);
    if (!ok) return 0;

    const int qrSize = qrcodegen_getSize(qr);
    const int border = 4;
    const int totalModules = qrSize + border * 2;
    const int imgSize = totalModules * modulePixels;

    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(imgSize) * static_cast<std::size_t>(imgSize) * 4, 255);
    for (int y = 0; y < qrSize; ++y) {
        for (int x = 0; x < qrSize; ++x) {
            if (!qrcodegen_getModule(qr, x, y)) continue;
            for (int py = 0; py < modulePixels; ++py) {
                for (int px = 0; px < modulePixels; ++px) {
                    int ix = (x + border) * modulePixels + px;
                    int iy = (y + border) * modulePixels + py;
                    std::size_t idx = (static_cast<std::size_t>(iy) * static_cast<std::size_t>(imgSize) + static_cast<std::size_t>(ix)) * 4;
                    rgba[idx + 0] = 16;
                    rgba[idx + 1] = 18;
                    rgba[idx + 2] = 24;
                    rgba[idx + 3] = 255;
                }
            }
        }
    }

    return nvgCreateImageRGBA(vg, imgSize, imgSize, NVG_IMAGE_NEAREST, rgba.data());
}

} // namespace folia::app
