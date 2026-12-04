#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include "folia/bg_ipc.hpp"
#include "folia/types.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {

using tsl::gfx::Color;
using tsl::gfx::Renderer;

struct RgbF {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

RgbF sourceDefaultAccent(std::uint8_t srcId) {
    switch (static_cast<folia::SourceId>(srcId)) {
        case folia::SourceId::Netease:   return {0.92f, 0.24f, 0.28f}; // NetEase Crimson
        case folia::SourceId::QQ:        return {0.18f, 0.80f, 0.44f}; // QQ Emerald
        case folia::SourceId::Navidrome: return {0.26f, 0.54f, 0.96f}; // Navidrome Blue
        case folia::SourceId::Local:
        default:                         return {0.46f, 0.44f, 0.92f}; // Local Indigo
    }
}

RgbF brightenRgb(const RgbF& c, float lift) {
    return {
        std::clamp(c.r + (1.0f - c.r) * lift, 0.0f, 1.0f),
        std::clamp(c.g + (1.0f - c.g) * lift, 0.0f, 1.0f),
        std::clamp(c.b + (1.0f - c.b) * lift, 0.0f, 1.0f),
    };
}

RgbF mixRgb(const RgbF& a, const RgbF& b, float t) {
    return {
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
    };
}

float rgbLum(const RgbF& c) {
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

Color rgbToTsl(const RgbF& c, u8 alpha4 = 0xF) {
    auto q = [](float v) -> u8 {
        return static_cast<u8>(std::clamp(static_cast<int>(std::lround(v * 15.0f)), 0, 15));
    };
    return Color{q(c.r), q(c.g), q(c.b), alpha4};
}

// Shared IPC + cover thumbnail + dynamic accent color state inside FoliaNX.ovl
struct SharedOvlState {
    folia::BgIpcClient ipc;
    folia::BgStatus status{};
    bool connected = false;

    std::uint32_t coverRev = 0;
    bool hasCoverArt = false;
    std::array<std::uint8_t, folia::kBgCoverBytes> coverRgba{};

    RgbF curAccent{0.46f, 0.44f, 0.92f};
    RgbF curHighlight{0.68f, 0.72f, 0.98f};
    bool colorInitialized = false;

    std::chrono::steady_clock::time_point lastPoll{};
    std::chrono::steady_clock::time_point lastReconnect{};

    void syncCoverIfNeeded() {
        if (!connected) {
            hasCoverArt = false;
            coverRev = 0;
            return;
        }
        if (status.hasCoverArt == 0) {
            hasCoverArt = false;
            coverRev = status.coverRevision;
            return;
        }
        if (status.coverRevision != coverRev || !hasCoverArt) {
            std::uint32_t fetchedRev = 0;
            bool fetchedOk = false;
            if (ipc.getCoverArt(coverRgba.data(), coverRgba.size(), fetchedRev, fetchedOk)) {
                coverRev = fetchedRev;
                hasCoverArt = fetchedOk;
            }
        }
    }

    void updateDynamicTheme() {
        RgbF targetAcc = sourceDefaultAccent(status.sourceId);
        RgbF targetHi = brightenRgb(targetAcc, 0.38f);

        if (connected && status.hasCoverArt != 0 &&
            (status.accentR != 0 || status.accentG != 0 || status.accentB != 0)) {
            targetAcc = {
                static_cast<float>(status.accentR) / 255.0f,
                static_cast<float>(status.accentG) / 255.0f,
                static_cast<float>(status.accentB) / 255.0f,
            };
            // Ensure readable vibrancy on dark overlay panel
            const float lum = rgbLum(targetAcc);
            if (lum < 0.32f) {
                targetAcc = brightenRgb(targetAcc, 0.35f);
            }
            if (status.accentSubR != 0 || status.accentSubG != 0 || status.accentSubB != 0) {
                targetHi = {
                    static_cast<float>(status.accentSubR) / 255.0f,
                    static_cast<float>(status.accentSubG) / 255.0f,
                    static_cast<float>(status.accentSubB) / 255.0f,
                };
                if (rgbLum(targetHi) < 0.48f) {
                    targetHi = brightenRgb(targetAcc, 0.38f);
                }
            } else {
                targetHi = brightenRgb(targetAcc, 0.38f);
            }
        }

        if (!colorInitialized) {
            curAccent = targetAcc;
            curHighlight = targetHi;
            colorInitialized = true;
        } else {
            curAccent = mixRgb(curAccent, targetAcc, 0.16f);
            curHighlight = mixRgb(curHighlight, targetHi, 0.16f);
        }
    }

    void ensurePoll(int intervalMs = 150) {
        const auto now = std::chrono::steady_clock::now();
        if (!connected) {
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastReconnect).count() >= 1000) {
                lastReconnect = now;
                connected = ipc.connect();
                if (connected) {
                    if (!ipc.getStatus(status)) {
                        connected = false;
                    } else {
                        syncCoverIfNeeded();
                    }
                    lastPoll = now;
                }
            }
            updateDynamicTheme();
            return;
        }
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPoll).count() >= intervalMs) {
            lastPoll = now;
            if (!ipc.getStatus(status)) {
                connected = false;
                hasCoverArt = false;
            } else {
                syncCoverIfNeeded();
            }
        }
        updateDynamicTheme();
    }
};

SharedOvlState g_ovl;

std::string fmtTime(double sec) {
    int s = static_cast<int>(std::max(0.0, sec));
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", s / 60, s % 60);
    return buf;
}

std::string truncateUtf8(const std::string& s, std::size_t maxChars) {
    std::size_t count = 0;
    std::size_t i = 0;
    while (i < s.size() && count < maxChars) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (i + step > s.size()) break;
        i += step;
        ++count;
    }
    if (i < s.size()) return s.substr(0, i) + "...";
    return s;
}

// Crisp software drawing primitives on top of libtesla's RGBA4444 framebuffer
void fillRoundedRect(Renderer* r, s32 x, s32 y, s32 w, s32 h, s32 rad, Color col) {
    if (w <= 0 || h <= 0) return;
    rad = std::min(rad, std::min(w / 2, h / 2));
    if (rad <= 1) {
        r->drawRect(x, y, static_cast<s16>(w), static_cast<s16>(h), col);
        return;
    }
    r->drawRect(x + rad, y, static_cast<s16>(w - rad * 2), static_cast<s16>(h), col);
    r->drawRect(x, y + rad, static_cast<s16>(rad), static_cast<s16>(h - rad * 2), col);
    r->drawRect(x + w - rad, y + rad, static_cast<s16>(rad), static_cast<s16>(h - rad * 2), col);

    for (s32 dy = 0; dy < rad; ++dy) {
        const float fy = static_cast<float>(rad - dy) - 0.5f;
        const s32 dx = static_cast<s32>(std::floor(
            static_cast<float>(rad) - std::sqrt(std::max(0.0f, static_cast<float>(rad * rad) - fy * fy))));
        const s32 span = rad - dx;
        if (span > 0) {
            r->drawRect(x + dx, y + dy, static_cast<s16>(span), 1, col);
            r->drawRect(x + w - rad, y + dy, static_cast<s16>(span), 1, col);
            r->drawRect(x + dx, y + h - 1 - dy, static_cast<s16>(span), 1, col);
            r->drawRect(x + w - rad, y + h - 1 - dy, static_cast<s16>(span), 1, col);
        }
    }
}

void drawBorderBox(Renderer* r, s32 x, s32 y, s32 w, s32 h, s32 thick, Color col) {
    if (w <= 0 || h <= 0 || thick <= 0) return;
    r->drawRect(x, y, static_cast<s16>(w), static_cast<s16>(thick), col);
    r->drawRect(x, y + h - thick, static_cast<s16>(w), static_cast<s16>(thick), col);
    r->drawRect(x, y + thick, static_cast<s16>(thick), static_cast<s16>(h - thick * 2), col);
    r->drawRect(x + w - thick, y + thick, static_cast<s16>(thick), static_cast<s16>(h - thick * 2), col);
}

void fillCircle(Renderer* r, s32 cx, s32 cy, s32 rad, Color col) {
    for (s32 dy = -rad; dy <= rad; ++dy) {
        const s32 dx = static_cast<s32>(std::sqrt(std::max(0, rad * rad - dy * dy)));
        r->drawRect(cx - dx, cy + dy, static_cast<s16>(dx * 2 + 1), 1, col);
    }
}

// Render 48x48 RGBA8888 album cover art with smooth rounded corners + subtle cover-tinted rim
void drawRoundedCoverThumb(
    Renderer* r,
    s32 x,
    s32 y,
    const std::uint8_t* rgba,
    s32 dim,
    float rad,
    Color rimCol) {
    if (!rgba || dim <= 0) return;

    for (s32 py = 0; py < dim; ++py) {
        for (s32 px = 0; px < dim; ++px) {
            // Signed distance to rounded-square edge for antialiased corners
            const float cx = static_cast<float>(px) + 0.5f;
            const float cy = static_cast<float>(py) + 0.5f;
            const float half = static_cast<float>(dim) * 0.5f;
            const float qx = std::fabs(cx - half) - (half - rad);
            const float qy = std::fabs(cy - half) - (half - rad);
            const float outDist = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) +
                                            std::max(qy, 0.0f) * std::max(qy, 0.0f));
            const float inDist = std::min(std::max(qx, qy), 0.0f);
            const float sdf = outDist + inDist - rad;

            if (sdf > 0.8f) continue;

            const std::size_t idx = (static_cast<std::size_t>(py) * static_cast<std::size_t>(dim) +
                                     static_cast<std::size_t>(px)) * 4;
            u8 pr = static_cast<u8>((rgba[idx + 0] + 8) / 17);
            u8 pg = static_cast<u8>((rgba[idx + 1] + 8) / 17);
            u8 pb = static_cast<u8>((rgba[idx + 2] + 8) / 17);

            // Crisp 1px cover-tinted hairline frame around artwork edge
            if (sdf > -1.05f && sdf <= 0.25f) {
                pr = static_cast<u8>((static_cast<int>(pr) * 2 + static_cast<int>(rimCol.r)) / 3);
                pg = static_cast<u8>((static_cast<int>(pg) * 2 + static_cast<int>(rimCol.g)) / 3);
                pb = static_cast<u8>((static_cast<int>(pb) * 2 + static_cast<int>(rimCol.b)) / 3);
            }

            const float cov = std::clamp(0.75f - sdf, 0.0f, 1.0f);
            const u8 pa = static_cast<u8>(std::clamp(static_cast<int>(std::lround(cov * 15.0f)), 0, 15));
            if (pa == 0) continue;
            if (pa == 0xF) {
                r->setPixel(x + px, y + py, Color{pr, pg, pb, 0xF});
            } else {
                r->setPixelBlendSrc(x + px, y + py, Color{pr, pg, pb, pa});
            }
        }
    }
}

void drawPlayTriangle(Renderer* r, s32 cx, s32 cy, s32 halfH, Color col) {
    for (s32 dy = -halfH; dy <= halfH; ++dy) {
        const s32 len = std::max(1, (halfH - std::abs(dy)) * 15 / 10);
        r->drawRect(cx - halfH / 2 + 2, cy + dy, static_cast<s16>(len), 1, col);
    }
}

void drawPauseBars(Renderer* r, s32 cx, s32 cy, s32 halfH, Color col) {
    const s32 bw = std::max(3, halfH / 2);
    r->drawRect(cx - bw - 3, cy - halfH, static_cast<s16>(bw), static_cast<s16>(halfH * 2), col);
    r->drawRect(cx + 3, cy - halfH, static_cast<s16>(bw), static_cast<s16>(halfH * 2), col);
}

void drawPrevIcon(Renderer* r, s32 cx, s32 cy, Color col) {
    r->drawRect(cx - 8, cy - 7, 3, 14, col);
    for (s32 dy = -6; dy <= 6; ++dy) {
        const s32 len = std::max(1, (6 - std::abs(dy)) * 14 / 10);
        r->drawRect(cx + 6 - len, cy + dy, static_cast<s16>(len), 1, col);
    }
}

void drawNextIcon(Renderer* r, s32 cx, s32 cy, Color col) {
    for (s32 dy = -6; dy <= 6; ++dy) {
        const s32 len = std::max(1, (6 - std::abs(dy)) * 14 / 10);
        r->drawRect(cx - 6, cy + dy, static_cast<s16>(len), 1, col);
    }
    r->drawRect(cx + 5, cy - 7, 3, 14, col);
}

void drawSpeakerIcon(Renderer* r, s32 x, s32 y, Color col) {
    r->drawRect(x, y + 4, 4, 8, col);
    for (s32 i = 0; i < 6; ++i) {
        r->drawRect(x + 4 + i, y + 4 - i / 2, 1, static_cast<s16>(8 + i), col);
    }
    r->drawRect(x + 12, y + 4, 2, 8, col);
    r->drawRect(x + 16, y + 2, 2, 12, col);
}

const char* sourceBadgeText(std::uint8_t srcId) {
    switch (static_cast<folia::SourceId>(srcId)) {
        case folia::SourceId::Netease:   return "云";
        case folia::SourceId::QQ:        return "Q";
        case folia::SourceId::Navidrome: return "N";
        case folia::SourceId::Local:
        default:                         return "SD";
    }
}

const char* loopModeLabel(std::uint8_t mode) {
    switch (static_cast<folia::BgLoopMode>(mode)) {
        case folia::BgLoopMode::One:     return "单曲循环";
        case folia::BgLoopMode::Shuffle: return "随机播放";
        case folia::BgLoopMode::All:
        default:                         return "列表循环";
    }
}

// ============================================================================
// Main FoliaNX Tesla / Ultrahand Control Panel (448 x 720, standard stable layer)
// ============================================================================
class FoliaMainGui final : public tsl::Gui {
public:
    enum FocusRow : int {
        RowDeck = 0,      // Progress bar + Prev / Play / Next deck
        RowMusicVol = 1,  // Music volume slider (0..100%)
        RowGameVol = 2,   // Game volume slider (0..100%)
        RowLoopMode = 3,  // Loop mode: All / One / Shuffle
        RowLoadLocal = 4, // Quick-load sdmc:/music
        RowCount = 5,
    };

    tsl::elm::Element* createUI() override {
        return new tsl::elm::CustomDrawer([this](Renderer* r, s32 /*x*/, s32 /*y*/, s32 /*w*/, s32 /*h*/) {
            // Solid obsidian Tesla panel background
            r->fillScreen(Color{0x0, 0x0, 0x0, 0xE});

            const auto& st = g_ovl.status;
            const RgbF accF = g_ovl.curAccent;
            const RgbF hiF  = g_ovl.curHighlight;
            const Color dynAccent    = rgbToTsl(accF);
            const Color dynHighlight = rgbToTsl(hiF);
            const Color dynBright    = rgbToTsl(brightenRgb(accF, 0.30f));
            const Color dynTrackBg   = rgbToTsl(mixRgb({0.20f, 0.21f, 0.26f}, accF, 0.16f));
            const Color dynBtnTint   = rgbToTsl(mixRgb({0.14f, 0.15f, 0.20f}, accF, 0.22f));
            const Color srcColor     = rgbToTsl(sourceDefaultAccent(st.sourceId));

            const Color teal{0x2, 0xD, 0xB, 0xF};
            const Color white{0xF, 0xF, 0xF, 0xF};
            const Color subText{0x9, 0xA, 0xB, 0xF};
            const Color dimText{0x6, 0x7, 0x8, 0xF};
            const Color cardBg{0x1, 0x1, 0x2, 0xF};
            const Color focusRowBg = rgbToTsl(mixRgb({0.07f, 0.08f, 0.12f}, accF, 0.14f));

            // High-contrast glyph color on the dynamic-colored Play/Pause button
            const Color playIconCol = (rgbLum(accF) > 0.72f) ? Color{0x1, 0x1, 0x2, 0xF} : white;

            // 1. Header: Album cover thumbnail (or platform fallback badge) in front of platform name
            const s32 artX = 20, artY = 18, artDim = static_cast<s32>(folia::kBgCoverDim);
            if (g_ovl.connected && g_ovl.hasCoverArt) {
                drawRoundedCoverThumb(r, artX, artY, g_ovl.coverRgba.data(), artDim, 10.0f, dynHighlight);
            } else {
                fillRoundedRect(r, artX, artY, artDim, artDim, 10, srcColor);
                const char* badge = sourceBadgeText(st.sourceId);
                const auto [bw, bh] = r->drawString(badge, false, 0, 0, 22.0f, tsl::style::color::ColorTransparent);
                (void)bh;
                r->drawString(badge, false, artX + artDim / 2 - static_cast<s32>(bw) / 2, artY + 31, 22.0f, white);
            }

            const char* srcTitle = g_ovl.connected
                ? folia::sourceDisplayName(static_cast<folia::SourceId>(st.sourceId))
                : "FoliaNX 后台";
            r->drawString(srcTitle, false, 80, 42, 23.0f, white);

            // Platform accent dot + subtitle (e.g. "后台播放器 · 无损")
            fillCircle(r, 85, 58, 4, srcColor);
            std::string subHdr = "后台播放器";
            if (g_ovl.connected && st.queueCount > 0) {
                const auto q = static_cast<folia::AudioQuality>(std::clamp<int>(st.audioQuality, 0, 4));
                subHdr += std::string(" · ") + folia::audioQualityLabel(q);
            }
            r->drawString(subHdr.c_str(), false, 95, 64, 14.0f, subText);

            if (!g_ovl.connected) {
                fillRoundedRect(r, 20, 96, 408, 156, 12, cardBg);
                drawBorderBox(r, 20, 96, 408, 156, 2, Color{0xE, 0x4, 0x4, 0xF});
                r->drawString("未检测到后台模块 (folia-sys)", false, 36, 134, 20.0f, white);
                r->drawString("请在 Ultrahand「系统模块」中开启", false, 36, 168, 16.0f, subText);
                r->drawString("「FoliaNX 后台播放」后自动连接。", false, 36, 194, 16.0f, subText);
                r->drawString("TitleID: 42000000000F011A", false, 36, 228, 14.0f, dimText);

                r->drawRect(18, 656, 412, 1, Color{0x3, 0x3, 0x4, 0xF});
                r->drawString("\uE0E1 返回", false, 26, 694, 20.0f, white);
                return;
            }

            // Song title & metadata line
            const std::string title = st.title[0] ? truncateUtf8(st.title, 18) : "尚未播放曲目";
            r->drawString(title.c_str(), false, 22, 104, 23.0f, white);

            const char* stateLabel = "空闲";
            const auto pst = static_cast<folia::BgPlayState>(st.playState);
            if (pst == folia::BgPlayState::Playing) stateLabel = "正在播放";
            else if (pst == folia::BgPlayState::Paused) stateLabel = "已暂停";
            else if (pst == folia::BgPlayState::Loading) stateLabel = "缓冲中...";
            else if (pst == folia::BgPlayState::Error) stateLabel = "播放异常";

            char metaBuf[160];
            if (st.queueCount > 0 && st.queueIndex >= 0) {
                std::snprintf(metaBuf, sizeof(metaBuf), "%s · %d/%d · %s",
                              st.artist[0] ? truncateUtf8(st.artist, 10).c_str() : "未知歌手",
                              st.queueIndex + 1, st.queueCount, stateLabel);
            } else {
                std::snprintf(metaBuf, sizeof(metaBuf), "%s", st.statusMessage[0] ? st.statusMessage : stateLabel);
            }
            r->drawString(truncateUtf8(metaBuf, 28).c_str(), false, 22, 130, 15.0f, subText);

            // 2. Framed Transport Control Deck (cover-driven progress bar + play/pause styling)
            const s32 deckX = 20, deckY = 152, deckW = 408, deckH = 178;
            fillRoundedRect(r, deckX, deckY, deckW, deckH, 12, cardBg);
            if (focusRow_ == RowDeck) {
                drawBorderBox(r, deckX, deckY, deckW, deckH, 3, dynHighlight);
            } else {
                drawBorderBox(r, deckX, deckY, deckW, deckH, 1, dynTrackBg);
            }

            // Time labels & cover-colored progress bar
            const std::string posStr = fmtTime(st.positionSec);
            const std::string durStr = fmtTime(st.durationSec);
            r->drawString(posStr.c_str(), false, deckX + 18, deckY + 32, 15.0f, subText);
            const auto [dw, dh] = r->drawString(durStr.c_str(), false, 0, 0, 15.0f, tsl::style::color::ColorTransparent);
            (void)dh;
            r->drawString(durStr.c_str(), false, deckX + deckW - 18 - static_cast<s32>(dw), deckY + 32, 15.0f, subText);

            const s32 barX = deckX + 18, barY = deckY + 48, barW = deckW - 36;
            const double frac = (st.durationSec > 0.5) ? std::clamp(st.positionSec / st.durationSec, 0.0, 1.0) : 0.0;
            const s32 fillW = static_cast<s32>(barW * frac);
            fillRoundedRect(r, barX, barY, barW, 7, 3, dynTrackBg);
            if (fillW > 0) {
                fillRoundedRect(r, barX, barY, std::max<s32>(fillW, 6), 7, 3, dynAccent);
                // Glossy top sheen line on filled progress track
                if (fillW >= 8) {
                    r->drawRect(barX + 2, barY + 1, static_cast<s16>(fillW - 4), 2, dynBright);
                }
            }
            const bool seekFocused = (focusRow_ == RowDeck && deckSubIdx_ == 3);
            if (seekFocused) {
                fillCircle(r, barX + fillW, barY + 3, 10, dynHighlight);
            }
            fillCircle(r, barX + fillW, barY + 3, seekFocused ? 8 : 7, white);
            fillCircle(r, barX + fillW, barY + 3, seekFocused ? 5 : 4, dynAccent);

            // Prev / Play-Pause / Next circular buttons
            const s32 btnY = deckY + 104;
            const s32 prevCx = deckX + 78;
            const s32 playCx = deckX + deckW / 2;
            const s32 nextCx = deckX + deckW - 78;

            const bool prevSel = (focusRow_ == RowDeck && deckSubIdx_ == 0);
            const bool playSel = (focusRow_ == RowDeck && deckSubIdx_ == 1);
            const bool nextSel = (focusRow_ == RowDeck && deckSubIdx_ == 2);

            if (prevSel) fillCircle(r, prevCx, btnY, 26, dynHighlight);
            fillCircle(r, prevCx, btnY, 22, prevSel ? dynBtnTint : Color{0x3, 0x3, 0x4, 0xF});
            drawPrevIcon(r, prevCx, btnY, white);
            r->drawString("上一首", false, prevCx - 22, btnY + 42, 14.0f, prevSel ? white : subText);

            // Center Play/Pause button dynamically styled from album cover palette!
            if (playSel) {
                fillCircle(r, playCx, btnY, 34, white);
                fillCircle(r, playCx, btnY, 32, dynHighlight);
            } else {
                fillCircle(r, playCx, btnY, 30, dynBright);
            }
            fillCircle(r, playCx, btnY, 28, dynAccent);
            if (pst == folia::BgPlayState::Playing) {
                drawPauseBars(r, playCx, btnY, 10, playIconCol);
            } else {
                drawPlayTriangle(r, playCx, btnY, 11, playIconCol);
            }
            const char* ppText = (pst == folia::BgPlayState::Playing) ? "暂停" : "播放";
            r->drawString(ppText, false, playCx - 15, btnY + 44, 14.0f, playSel ? white : subText);

            if (nextSel) fillCircle(r, nextCx, btnY, 26, dynHighlight);
            fillCircle(r, nextCx, btnY, 22, nextSel ? dynBtnTint : Color{0x3, 0x3, 0x4, 0xF});
            drawNextIcon(r, nextCx, btnY, white);
            r->drawString("下一首", false, nextCx - 22, btnY + 42, 14.0f, nextSel ? white : subText);

            const char* deckHint = seekFocused
                ? "←/→ 快退/快进 10 秒 · ↑/↓ 切焦点"
                : "←/→ 选按钮 · Y 调进度 · A 确认";
            r->drawString(deckHint, false, deckX + 74, deckY + deckH - 10, 12.5f, dimText);

            // 3. Volume Mixing Section (音乐音量 follows dynamic cover color; 游戏音量 uses Switch teal)
            const s32 secY = 358;
            r->drawRect(22, secY - 14, 3, 18, dynAccent);
            r->drawString("音量混合", false, 34, secY + 2, 16.0f, subText);

            auto drawVolumeRow = [&](s32 ry, const char* label, float val, bool focused, bool available, Color barCol) {
                if (focused) {
                    fillRoundedRect(r, 20, ry, 408, 68, 8, focusRowBg);
                    drawBorderBox(r, 20, ry, 408, 68, 2, dynHighlight);
                }
                drawSpeakerIcon(r, 32, ry + 26, focused ? white : subText);
                r->drawString(label, false, 64, ry + 27, 17.0f, white);

                char pct[32];
                if (!available) {
                    std::snprintf(pct, sizeof(pct), "%d%% (待进入游戏)", static_cast<int>(std::round(val * 100.0f)));
                } else {
                    std::snprintf(pct, sizeof(pct), "%d%%", static_cast<int>(std::round(val * 100.0f)));
                }
                const auto [pw, ph] = r->drawString(pct, false, 0, 0, 16.0f, tsl::style::color::ColorTransparent);
                (void)ph;
                r->drawString(pct, false, 412 - static_cast<s32>(pw), ry + 27, 16.0f, available ? barCol : dimText);

                const s32 sx = 64, sy = ry + 47, sw = 348;
                const s32 fw = static_cast<s32>(std::clamp(val, 0.0f, 1.0f) * sw);
                fillRoundedRect(r, sx, sy, sw, 6, 3, Color{0x3, 0x3, 0x4, 0xF});
                if (fw > 0) fillRoundedRect(r, sx, sy, std::max<s32>(fw, 6), 6, 3, barCol);
                fillCircle(r, sx + fw, sy + 3, focused ? 8 : 6, white);
                fillCircle(r, sx + fw, sy + 3, focused ? 4 : 3, barCol);
            };

            drawVolumeRow(374, "音乐音量", st.musicVolume, focusRow_ == RowMusicVol, true, dynAccent);
            drawVolumeRow(452, "游戏音量", st.gameVolume, focusRow_ == RowGameVol,
                          st.gameAudioAvailable != 0 || st.gameVolume >= 0.0f, teal);

            // 4. Loop Mode & Local Quick-Load rows
            auto drawSimpleRow = [&](s32 ry, const char* leftTxt, const char* rightTxt, bool focused) {
                if (focused) {
                    fillRoundedRect(r, 20, ry, 408, 46, 8, focusRowBg);
                    drawBorderBox(r, 20, ry, 408, 46, 2, dynHighlight);
                }
                r->drawString(leftTxt, false, 32, ry + 30, 17.0f, white);
                const auto [rw, rh] = r->drawString(rightTxt, false, 0, 0, 16.0f, tsl::style::color::ColorTransparent);
                (void)rh;
                r->drawString(rightTxt, false, 412 - static_cast<s32>(rw), ry + 30, 16.0f, dynHighlight);
            };

            drawSimpleRow(538, "播放模式", loopModeLabel(st.loopMode), focusRow_ == RowLoopMode);
            drawSimpleRow(592, "载入本地曲库", "sdmc:/music", focusRow_ == RowLoadLocal);

            // Footer
            r->drawRect(18, 656, 412, 1, Color{0x3, 0x3, 0x4, 0xF});
            r->drawString("\uE0E1 返回   \uE0E0 确认   \uE0E2 切歌   \uE0E3 进度", false, 24, 694, 18.0f, white);
        });
    }

    void update() override {
        g_ovl.ensurePoll(160);
    }

    bool handleInput(u64 keysDown, u64 /*keysHeld*/, const HidTouchState& touchPos, JoystickPosition /*left*/, JoystickPosition /*right*/) override {
        if (keysDown & HidNpadButton_B) {
            tsl::goBack();
            return true;
        }
        if (!g_ovl.connected) {
            return true;
        }

        // Direct touch support for progress bar, Prev/Play/Next, volume sliders & action rows
        const bool touching = (touchPos.diameter_x > 0 || touchPos.x > 0 || touchPos.y > 0);
        if (touching && !wasTouching_ && touchPos.x < 448) {
            const s32 tx = static_cast<s32>(touchPos.x);
            const s32 ty = static_cast<s32>(touchPos.y);
            if (ty >= 186 && ty <= 220 && tx >= 34 && tx <= 414 && g_ovl.status.durationSec > 1.0) {
                const double frac = std::clamp(static_cast<double>(tx - 38) / 372.0, 0.0, 1.0);
                g_ovl.ipc.seekSeconds(frac * g_ovl.status.durationSec);
                g_ovl.lastPoll = {};
                wasTouching_ = true;
                return true;
            }
            if (ty >= 220 && ty <= 306) {
                focusRow_ = RowDeck;
                if (tx < 156) { deckSubIdx_ = 0; g_ovl.ipc.prevTrack(); }
                else if (tx > 292) { deckSubIdx_ = 2; g_ovl.ipc.nextTrack(); }
                else { deckSubIdx_ = 1; g_ovl.ipc.playPause(); }
                g_ovl.lastPoll = {};
                wasTouching_ = true;
                return true;
            }
            if (ty >= 374 && ty <= 442 && tx >= 56 && tx <= 420) {
                focusRow_ = RowMusicVol;
                const float v = std::clamp(static_cast<float>(tx - 64) / 348.0f, 0.0f, 1.0f);
                g_ovl.status.musicVolume = v;
                g_ovl.ipc.setMusicVolume(v);
                wasTouching_ = true;
                return true;
            }
            if (ty >= 452 && ty <= 520 && tx >= 56 && tx <= 420) {
                focusRow_ = RowGameVol;
                const float v = std::clamp(static_cast<float>(tx - 64) / 348.0f, 0.0f, 1.0f);
                g_ovl.status.gameVolume = v;
                g_ovl.ipc.setGameVolume(v);
                wasTouching_ = true;
                return true;
            }
            if (ty >= 538 && ty <= 584) {
                focusRow_ = RowLoopMode;
                const int nextMode = (static_cast<int>(g_ovl.status.loopMode) + 1) % 3;
                g_ovl.status.loopMode = static_cast<std::uint8_t>(nextMode);
                g_ovl.ipc.setLoopMode(static_cast<folia::BgLoopMode>(nextMode));
                wasTouching_ = true;
                return true;
            }
            if (ty >= 592 && ty <= 638) {
                focusRow_ = RowLoadLocal;
                g_ovl.ipc.loadLocalLibraryAndPlay();
                g_ovl.lastPoll = {};
                wasTouching_ = true;
                return true;
            }
        }
        wasTouching_ = touching;

        if (keysDown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
            if (focusRow_ == RowDeck && deckSubIdx_ != 3) {
                deckSubIdx_ = 3; // Move up onto progress bar
            } else {
                focusRow_ = (focusRow_ - 1 + RowCount) % RowCount;
                if (focusRow_ == RowDeck) deckSubIdx_ = 1;
            }
            return true;
        }
        if (keysDown & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
            if (focusRow_ == RowDeck && deckSubIdx_ == 3) {
                deckSubIdx_ = 1; // Move down from progress bar to Play button
            } else {
                focusRow_ = (focusRow_ + 1) % RowCount;
                if (focusRow_ == RowDeck) deckSubIdx_ = 1;
            }
            return true;
        }

        const bool leftPressed  = (keysDown & (HidNpadButton_Left | HidNpadButton_StickLLeft)) != 0;
        const bool rightPressed = (keysDown & (HidNpadButton_Right | HidNpadButton_StickLRight)) != 0;

        if (leftPressed || rightPressed) {
            const int dir = rightPressed ? 1 : -1;
            if (focusRow_ == RowDeck) {
                if (deckSubIdx_ == 3) {
                    const double next = std::max(0.0, g_ovl.status.positionSec + dir * 10.0);
                    g_ovl.ipc.seekSeconds(next);
                    g_ovl.lastPoll = {};
                } else {
                    deckSubIdx_ = std::clamp(deckSubIdx_ + dir, 0, 2);
                }
            } else if (focusRow_ == RowMusicVol) {
                const float v = std::clamp(std::round((g_ovl.status.musicVolume + dir * 0.05f) * 20.0f) / 20.0f, 0.0f, 1.0f);
                g_ovl.status.musicVolume = v;
                g_ovl.ipc.setMusicVolume(v);
            } else if (focusRow_ == RowGameVol) {
                const float v = std::clamp(std::round((g_ovl.status.gameVolume + dir * 0.05f) * 20.0f) / 20.0f, 0.0f, 1.0f);
                g_ovl.status.gameVolume = v;
                g_ovl.ipc.setGameVolume(v);
            } else if (focusRow_ == RowLoopMode) {
                const int nextMode = (static_cast<int>(g_ovl.status.loopMode) + dir + 3) % 3;
                g_ovl.status.loopMode = static_cast<std::uint8_t>(nextMode);
                g_ovl.ipc.setLoopMode(static_cast<folia::BgLoopMode>(nextMode));
            }
            return true;
        }

        if (keysDown & HidNpadButton_Y) {
            focusRow_ = RowDeck;
            deckSubIdx_ = (deckSubIdx_ == 3) ? 1 : 3;
            return true;
        }
        if (keysDown & HidNpadButton_X) {
            g_ovl.ipc.nextTrack();
            g_ovl.lastPoll = {};
            return true;
        }

        if (keysDown & HidNpadButton_A) {
            if (focusRow_ == RowDeck) {
                if (deckSubIdx_ == 0) g_ovl.ipc.prevTrack();
                else if (deckSubIdx_ == 1) g_ovl.ipc.playPause();
                else if (deckSubIdx_ == 2) g_ovl.ipc.nextTrack();
                else g_ovl.ipc.playPause();
                g_ovl.lastPoll = {};
            } else if (focusRow_ == RowLoopMode) {
                const int nextMode = (static_cast<int>(g_ovl.status.loopMode) + 1) % 3;
                g_ovl.status.loopMode = static_cast<std::uint8_t>(nextMode);
                g_ovl.ipc.setLoopMode(static_cast<folia::BgLoopMode>(nextMode));
            } else if (focusRow_ == RowLoadLocal) {
                g_ovl.ipc.loadLocalLibraryAndPlay();
                g_ovl.lastPoll = {};
            }
            return true;
        }

        return true;
    }

private:
    int focusRow_ = RowDeck;
    int deckSubIdx_ = 1; // 0=Prev, 1=Play/Pause, 2=Next, 3=ProgressBar
    bool wasTouching_ = false;
};

class FoliaOverlay final : public tsl::Overlay {
public:
    void initServices() override {
        g_ovl.connected = g_ovl.ipc.connect();
        if (g_ovl.connected) {
            if (g_ovl.ipc.getStatus(g_ovl.status)) {
                g_ovl.syncCoverIfNeeded();
            }
            g_ovl.updateDynamicTheme();
        }
    }

    void exitServices() override {
        g_ovl.ipc.disconnect();
        g_ovl.connected = false;
        g_ovl.hasCoverArt = false;
    }

    void onShow() override {
        g_ovl.lastPoll = {};
        g_ovl.ensurePoll(0);
    }

    void onHide() override {}

    std::unique_ptr<tsl::Gui> loadInitialGui() override {
        return initially<FoliaMainGui>();
    }
};

} // namespace

int main(int argc, char** argv) {
    TeslaFPS = 30;
    return tsl::loop<FoliaOverlay>(argc, argv);
}
