#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include "folia/bg_ipc.hpp"
#include "folia/types.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {

using tsl::gfx::Color;
using tsl::gfx::Renderer;

// Shared state between Overlay, Main Control Panel, and Floating Lyric HUD
struct SharedOvlState {
    folia::BgIpcClient ipc;
    folia::BgStatus status{};
    bool connected = false;
    bool inFloatingLyrics = false;
    std::chrono::steady_clock::time_point lastPoll{};
    std::chrono::steady_clock::time_point lastReconnect{};

    void ensurePoll(int intervalMs = 150) {
        const auto now = std::chrono::steady_clock::now();
        if (!connected) {
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastReconnect).count() >= 1000) {
                lastReconnect = now;
                connected = ipc.connect();
                if (connected) {
                    if (!ipc.getStatus(status)) {
                        connected = false;
                    }
                    lastPoll = now;
                }
            }
            return;
        }
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPoll).count() >= intervalMs) {
            lastPoll = now;
            if (!ipc.getStatus(status)) {
                connected = false;
            }
        }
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
        const s32 dx = static_cast<s32>(std::floor(static_cast<float>(rad) - std::sqrt(std::max(0.0f, static_cast<float>(rad * rad) - fy * fy))));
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

Color sourceAccentColor(std::uint8_t srcId) {
    switch (static_cast<folia::SourceId>(srcId)) {
        case folia::SourceId::Netease:   return {0xE, 0x2, 0x3, 0xF}; // NetEase Crimson
        case folia::SourceId::QQ:        return {0x2, 0xC, 0x6, 0xF}; // QQ Emerald
        case folia::SourceId::Navidrome: return {0x3, 0x7, 0xF, 0xF}; // Navidrome Blue
        case folia::SourceId::Local:
        default:                         return {0x6, 0x6, 0xE, 0xF}; // Local Indigo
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

void restoreMenuLayer() {
    if (g_ovl.inFloatingLyrics) {
        g_ovl.inFloatingLyrics = false;
        FullMode = true;
        Renderer::getRenderer().reconfigureLayer(448, 720, 0, 0);
        tsl::hlp::requestForeground(true);
    }
}

// ============================================================================
// In-Game Floating Lyrics HUD (Top / Bottom, full-width transparent layer,
// returns gamepad focus to the running game, double-tap lyric bar to return!)
// ============================================================================
class FloatingLyricGui final : public tsl::Gui {
public:
    explicit FloatingLyricGui(folia::BgLyricPosition pos)
        : pos_(pos == folia::BgLyricPosition::Bottom ? folia::BgLyricPosition::Bottom : folia::BgLyricPosition::Top) {}

    ~FloatingLyricGui() override {
        restoreMenuLayer();
    }

    tsl::elm::Element* createUI() override {
        g_ovl.inFloatingLyrics = true;
        FullMode = false;
        const u32 layerY = (pos_ == folia::BgLyricPosition::Bottom) ? (1080 - 192) : 0;
        Renderer::getRenderer().reconfigureLayer(1280, 128, 0, layerY);
        // Release gamepad input back to the running Switch game!
        tsl::hlp::requestForeground(false);

        return new tsl::elm::CustomDrawer([this](Renderer* r, s32 /*x*/, s32 /*y*/, s32 /*w*/, s32 /*h*/) {
            r->clearScreen();

            const auto& st = g_ovl.status;
            std::string mainLine = st.currentLyric[0] ? std::string(st.currentLyric) : std::string();
            std::string subLine  = st.currentLyricTrans[0] ? std::string(st.currentLyricTrans) : std::string();

            if (mainLine.empty()) {
                if (st.title[0]) {
                    mainLine = std::string("♪ ") + st.title;
                    if (st.artist[0]) subLine = st.artist;
                } else {
                    mainLine = "FoliaNX 悬浮歌词 · 等待播放";
                    subLine = "双击歌词区域返回控制面板";
                }
            } else if (subLine.empty() && st.nextLyric[0]) {
                subLine = st.nextLyric;
            }

            mainLine = truncateUtf8(mainLine, 42);
            subLine  = truncateUtf8(subLine, 48);

            const auto [mainW, mainH] = r->drawString(mainLine.c_str(), false, 0, 0, 26.0f, tsl::style::color::ColorTransparent);
            const auto [subW, subH]   = subLine.empty()
                ? std::pair<u32, u32>{0, 0}
                : r->drawString(subLine.c_str(), false, 0, 0, 18.0f, tsl::style::color::ColorTransparent);
            (void)mainH;
            (void)subH;

            const s32 contentW = static_cast<s32>(std::max(mainW, subW));
            const s32 pillW = std::clamp(contentW + 64, 340, 1140);
            const s32 pillH = subLine.empty() ? 58 : 88;
            const s32 pillX = (1280 - pillW) / 2;
            const s32 pillY = (pos_ == folia::BgLyricPosition::Bottom) ? (128 - pillH - 16) : 16;

            // Frosted obsidian lyric capsule with crisp hairline accent
            fillRoundedRect(r, pillX, pillY, pillW, pillH, 18, Color{0x1, 0x1, 0x2, 0xB});
            const Color accent = sourceAccentColor(st.sourceId);
            r->drawRect(pillX + 20, pillY + 2, static_cast<s16>(pillW - 40), 2, Color{accent.r, accent.g, accent.b, 0xA});

            // Subtle drop shadow + main lyric line
            const s32 mainX = (1280 - static_cast<s32>(mainW)) / 2;
            const s32 mainY = pillY + (subLine.empty() ? 38 : 37);
            r->drawString(mainLine.c_str(), false, mainX + 1, mainY + 1, 26.0f, Color{0x0, 0x0, 0x0, 0xC});
            r->drawString(mainLine.c_str(), false, mainX, mainY, 26.0f, Color{0xF, 0xF, 0xF, 0xF});

            if (!subLine.empty()) {
                const s32 subX = (1280 - static_cast<s32>(subW)) / 2;
                const s32 subY = pillY + 69;
                const Color subCol = st.currentLyricTrans[0] ? Color{0x6, 0xE, 0xD, 0xF} : Color{0xA, 0xB, 0xC, 0xD};
                r->drawString(subLine.c_str(), false, subX, subY, 18.0f, subCol);
            }
        });
    }

    void update() override {
        g_ovl.ensurePoll(120);
        // Live-react if position was changed remotely (e.g. from Foreground app)
        const auto curPos = static_cast<folia::BgLyricPosition>(g_ovl.status.lyricPosition);
        if (curPos == folia::BgLyricPosition::Hidden) {
            restoreMenuLayer();
            tsl::goBack();
            return;
        }
        if (curPos != pos_) {
            pos_ = curPos;
            const u32 layerY = (pos_ == folia::BgLyricPosition::Bottom) ? (1080 - 192) : 0;
            Renderer::getRenderer().reconfigureLayer(1280, 128, 0, layerY);
        }
    }

    bool handleInput(u64 /*keysDown*/, u64 /*keysHeld*/, const HidTouchState& touchPos, JoystickPosition /*left*/, JoystickPosition /*right*/) override {
        // Detect double-tap inside the Top or Bottom lyric strip to return to the control panel!
        const bool touching = (touchPos.diameter_x > 0 || touchPos.x > 0 || touchPos.y > 0);
        if (touching && !wasTouching_) {
            const bool inHitBand = (pos_ == folia::BgLyricPosition::Top)
                ? (touchPos.y <= 156)
                : (touchPos.y >= 564);
            if (inHitBand) {
                const auto now = std::chrono::steady_clock::now();
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTapTime_).count();
                if (hasFirstTap_ && ms >= 40 && ms <= 520) {
                    hasFirstTap_ = false;
                    wasTouching_ = true;
                    restoreMenuLayer();
                    tsl::goBack();
                    return true;
                }
                lastTapTime_ = now;
                hasFirstTap_ = true;
            }
        }
        wasTouching_ = touching;
        // Consume all local GUI dispatch so in-game button presses never close the lyric HUD
        return true;
    }

private:
    folia::BgLyricPosition pos_ = folia::BgLyricPosition::Top;
    bool wasTouching_ = false;
    bool hasFirstTap_ = false;
    std::chrono::steady_clock::time_point lastTapTime_{};
};

// ============================================================================
// Main FoliaNX Tesla / Ultrahand Control Panel (448 x 720)
// ============================================================================
class FoliaMainGui final : public tsl::Gui {
public:
    enum FocusRow : int {
        RowDeck = 0,          // Progress bar + Prev / Play / Next deck
        RowFloatingLyric = 1, // Enter Floating Lyrics + ←/→ Top/Bottom/Hidden
        RowMusicVol = 2,      // Music volume slider (0..100%)
        RowGameVol = 3,       // Game volume slider (0..100%)
        RowLoopMode = 4,      // Loop mode: All / One / Shuffle
        RowLoadLocal = 5,     // Quick-load sdmc:/music
        RowCount = 6,
    };

    tsl::elm::Element* createUI() override {
        return new tsl::elm::CustomDrawer([this](Renderer* r, s32 /*x*/, s32 /*y*/, s32 /*w*/, s32 /*h*/) {
            // Solid obsidian Tesla panel background
            r->fillScreen(Color{0x0, 0x0, 0x0, 0xE});

            const auto& st = g_ovl.status;
            const Color accent = sourceAccentColor(st.sourceId);
            const Color teal{0x2, 0xD, 0xB, 0xF};
            const Color white{0xF, 0xF, 0xF, 0xF};
            const Color subText{0x9, 0xA, 0xB, 0xF};
            const Color dimText{0x6, 0x7, 0x8, 0xF};
            const Color focusCyan{0x3, 0xC, 0xF, 0xF};
            const Color cardBg{0x1, 0x1, 0x2, 0xF};

            // 1. Header: Platform icon badge + source name + song title/artist
            fillRoundedRect(r, 20, 20, 44, 44, 10, accent);
            const char* badge = sourceBadgeText(st.sourceId);
            const auto [bw, bh] = r->drawString(badge, false, 0, 0, 22.0f, tsl::style::color::ColorTransparent);
            (void)bh;
            r->drawString(badge, false, 42 - static_cast<s32>(bw) / 2, 49, 22.0f, white);

            const char* srcTitle = g_ovl.connected
                ? folia::sourceDisplayName(static_cast<folia::SourceId>(st.sourceId))
                : "FoliaNX 后台";
            r->drawString(srcTitle, false, 76, 42, 23.0f, white);
            r->drawString("后台播放器", false, 76, 63, 14.0f, subText);

            if (!g_ovl.connected) {
                // Friendly prompt when folia-sys sysmodule isn't enabled
                fillRoundedRect(r, 20, 96, 408, 150, 12, cardBg);
                drawBorderBox(r, 20, 96, 408, 150, 2, Color{0xE, 0x4, 0x4, 0xF});
                r->drawString("未检测到后台模块 (folia-sys)", false, 36, 134, 20.0f, white);
                r->drawString("请在 Ultrahand「系统模块」中开启", false, 36, 168, 16.0f, subText);
                r->drawString("「FoliaNX 后台播放」后自动连接。", false, 36, 194, 16.0f, subText);
                r->drawString("TitleID: 42000000000F011A", false, 36, 226, 14.0f, dimText);

                // Footer
                r->drawRect(18, 650, 412, 1, Color{0x3, 0x3, 0x4, 0xF});
                r->drawString("\uE0E1 返回", false, 26, 692, 20.0f, white);
                return;
            }

            // Song title & metadata line
            const std::string title = st.title[0] ? truncateUtf8(st.title, 18) : "尚未播放曲目";
            r->drawString(title.c_str(), false, 22, 102, 23.0f, white);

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
            r->drawString(truncateUtf8(metaBuf, 28).c_str(), false, 22, 128, 15.0f, subText);

            // 2. Framed Transport Control Deck (matches MusicBox screenshot!)
            const s32 deckX = 20, deckY = 148, deckW = 408, deckH = 166;
            fillRoundedRect(r, deckX, deckY, deckW, deckH, 10, cardBg);
            if (focusRow_ == RowDeck) {
                drawBorderBox(r, deckX, deckY, deckW, deckH, 3, focusCyan);
            } else {
                drawBorderBox(r, deckX, deckY, deckW, deckH, 1, Color{0x3, 0x3, 0x4, 0xF});
            }

            // Time labels & progress bar
            const std::string posStr = fmtTime(st.positionSec);
            const std::string durStr = fmtTime(st.durationSec);
            r->drawString(posStr.c_str(), false, deckX + 18, deckY + 30, 15.0f, subText);
            const auto [dw, dh] = r->drawString(durStr.c_str(), false, 0, 0, 15.0f, tsl::style::color::ColorTransparent);
            (void)dh;
            r->drawString(durStr.c_str(), false, deckX + deckW - 18 - static_cast<s32>(dw), deckY + 30, 15.0f, subText);

            const s32 barX = deckX + 18, barY = deckY + 46, barW = deckW - 36;
            const double frac = (st.durationSec > 0.5) ? std::clamp(st.positionSec / st.durationSec, 0.0, 1.0) : 0.0;
            const s32 fillW = static_cast<s32>(barW * frac);
            r->drawRect(barX, barY, static_cast<s16>(barW), 6, Color{0x3, 0x3, 0x4, 0xF});
            if (fillW > 0) {
                r->drawRect(barX, barY, static_cast<s16>(fillW), 6, accent);
            }
            const bool seekFocused = (focusRow_ == RowDeck && deckSubIdx_ == 3);
            fillCircle(r, barX + fillW, barY + 3, seekFocused ? 9 : 7, white);
            fillCircle(r, barX + fillW, barY + 3, seekFocused ? 5 : 4, seekFocused ? focusCyan : accent);

            // Prev / Play-Pause / Next circular buttons
            const s32 btnY = deckY + 96;
            const s32 prevCx = deckX + 78;
            const s32 playCx = deckX + deckW / 2;
            const s32 nextCx = deckX + deckW - 78;

            auto drawBtnRing = [&](s32 cx, s32 rad, bool sel) {
                if (sel) fillCircle(r, cx, btnY, rad + 4, focusCyan);
            };

            drawBtnRing(prevCx, 22, focusRow_ == RowDeck && deckSubIdx_ == 0);
            fillCircle(r, prevCx, btnY, 22, Color{0x3, 0x3, 0x4, 0xF});
            drawPrevIcon(r, prevCx, btnY, white);
            r->drawString("上一首", false, prevCx - 22, btnY + 40, 14.0f, (focusRow_ == RowDeck && deckSubIdx_ == 0) ? white : subText);

            drawBtnRing(playCx, 28, focusRow_ == RowDeck && deckSubIdx_ == 1);
            fillCircle(r, playCx, btnY, 28, accent);
            if (pst == folia::BgPlayState::Playing) {
                drawPauseBars(r, playCx, btnY, 10, white);
            } else {
                drawPlayTriangle(r, playCx, btnY, 11, white);
            }
            const char* ppText = (pst == folia::BgPlayState::Playing) ? "暂停" : "播放";
            r->drawString(ppText, false, playCx - 15, btnY + 42, 14.0f, (focusRow_ == RowDeck && deckSubIdx_ == 1) ? white : subText);

            drawBtnRing(nextCx, 22, focusRow_ == RowDeck && deckSubIdx_ == 2);
            fillCircle(r, nextCx, btnY, 22, Color{0x3, 0x3, 0x4, 0xF});
            drawNextIcon(r, nextCx, btnY, white);
            r->drawString("下一首", false, nextCx - 22, btnY + 40, 14.0f, (focusRow_ == RowDeck && deckSubIdx_ == 2) ? white : subText);

            const char* deckHint = (deckSubIdx_ == 3)
                ? "←/→ 快退/快进 10 秒 · ↑/↓ 切焦点"
                : "←/→ 选按钮 · Y 调进度 · A 确认";
            r->drawString(deckHint, false, deckX + 74, deckY + deckH - 8, 12.5f, dimText);

            // 3. Floating Lyrics row (顶部 / 底部 / 隐藏 selectable via ←/→, A to enter floating HUD!)
            const s32 lyrY = 330;
            if (focusRow_ == RowFloatingLyric) {
                fillRoundedRect(r, 20, lyrY, 408, 54, 8, Color{0x1, 0x2, 0x3, 0xF});
                drawBorderBox(r, 20, lyrY, 408, 54, 2, focusCyan);
            }
            r->drawString("悬浮歌词", false, 32, lyrY + 35, 21.0f, white);

            const auto lyrPos = static_cast<folia::BgLyricPosition>(st.lyricPosition);
            std::string lyrVal;
            if (lyrPos == folia::BgLyricPosition::Top)         lyrVal = "顶部 · 双击返回";
            else if (lyrPos == folia::BgLyricPosition::Bottom) lyrVal = "底部 · 双击返回";
            else                                               lyrVal = "隐藏 (←/→ 开启)";
            const auto [lw, lh] = r->drawString(lyrVal.c_str(), false, 0, 0, 17.0f, tsl::style::color::ColorTransparent);
            (void)lh;
            r->drawString(lyrVal.c_str(), false, 416 - static_cast<s32>(lw), lyrY + 34, 17.0f,
                          lyrPos == folia::BgLyricPosition::Hidden ? subText : teal);

            // 4. Volume Mixing Section (音乐音量 & 游戏音量)
            const s32 secY = 404;
            r->drawRect(22, secY - 14, 3, 18, subText);
            r->drawString("音量混合", false, 34, secY + 2, 16.0f, subText);

            auto drawVolumeRow = [&](s32 ry, const char* label, float val, bool focused, bool available) {
                if (focused) {
                    fillRoundedRect(r, 20, ry, 408, 66, 8, Color{0x1, 0x2, 0x3, 0xF});
                    drawBorderBox(r, 20, ry, 408, 66, 2, focusCyan);
                }
                drawSpeakerIcon(r, 32, ry + 26, focused ? white : subText);
                r->drawString(label, false, 64, ry + 26, 17.0f, white);

                char pct[32];
                if (!available) {
                    std::snprintf(pct, sizeof(pct), "%d%% (待进入游戏)", static_cast<int>(std::round(val * 100.0f)));
                } else {
                    std::snprintf(pct, sizeof(pct), "%d%%", static_cast<int>(std::round(val * 100.0f)));
                }
                const auto [pw, ph] = r->drawString(pct, false, 0, 0, 16.0f, tsl::style::color::ColorTransparent);
                (void)ph;
                r->drawString(pct, false, 412 - static_cast<s32>(pw), ry + 26, 16.0f, available ? teal : dimText);

                const s32 sx = 64, sy = ry + 45, sw = 348;
                const s32 fw = static_cast<s32>(std::clamp(val, 0.0f, 1.0f) * sw);
                r->drawRect(sx, sy, static_cast<s16>(sw), 6, Color{0x3, 0x3, 0x4, 0xF});
                if (fw > 0) r->drawRect(sx, sy, static_cast<s16>(fw), 6, teal);
                fillCircle(r, sx + fw, sy + 3, focused ? 8 : 6, white);
            };

            drawVolumeRow(418, "音乐音量", st.musicVolume, focusRow_ == RowMusicVol, true);
            drawVolumeRow(490, "游戏音量", st.gameVolume, focusRow_ == RowGameVol, st.gameAudioAvailable != 0 || st.gameVolume >= 0.0f);

            // 5. Loop Mode & Local Quick-Load rows
            auto drawSimpleRow = [&](s32 ry, const char* leftTxt, const char* rightTxt, bool focused) {
                if (focused) {
                    fillRoundedRect(r, 20, ry, 408, 42, 8, Color{0x1, 0x2, 0x3, 0xF});
                    drawBorderBox(r, 20, ry, 408, 42, 2, focusCyan);
                }
                r->drawString(leftTxt, false, 32, ry + 28, 17.0f, white);
                const auto [rw, rh] = r->drawString(rightTxt, false, 0, 0, 16.0f, tsl::style::color::ColorTransparent);
                (void)rh;
                r->drawString(rightTxt, false, 412 - static_cast<s32>(rw), ry + 28, 16.0f, teal);
            };

            drawSimpleRow(564, "播放模式", loopModeLabel(st.loopMode), focusRow_ == RowLoopMode);
            drawSimpleRow(608, "载入本地曲库", "sdmc:/music", focusRow_ == RowLoadLocal);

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

        // Touch support for direct tapping on Play/Prev/Next, progress bar, floating lyrics & sliders
        const bool touching = (touchPos.diameter_x > 0 || touchPos.x > 0 || touchPos.y > 0);
        if (touching && !wasTouching_ && touchPos.x < 448) {
            const s32 tx = static_cast<s32>(touchPos.x);
            const s32 ty = static_cast<s32>(touchPos.y);
            if (ty >= 184 && ty <= 216 && tx >= 34 && tx <= 414 && g_ovl.status.durationSec > 1.0) {
                const double frac = std::clamp(static_cast<double>(tx - 38) / 372.0, 0.0, 1.0);
                g_ovl.ipc.seekSeconds(frac * g_ovl.status.durationSec);
                g_ovl.lastPoll = {};
                wasTouching_ = true;
                return true;
            }
            if (ty >= 216 && ty <= 290) {
                if (tx < 156) g_ovl.ipc.prevTrack();
                else if (tx > 292) g_ovl.ipc.nextTrack();
                else g_ovl.ipc.playPause();
                g_ovl.lastPoll = {};
                wasTouching_ = true;
                return true;
            }
            if (ty >= 330 && ty <= 384) {
                focusRow_ = RowFloatingLyric;
                if (tx >= 260) {
                    cycleLyricPos(1);
                } else {
                    enterFloatingLyrics();
                }
                wasTouching_ = true;
                return true;
            }
            if (ty >= 418 && ty <= 484 && tx >= 56 && tx <= 420) {
                focusRow_ = RowMusicVol;
                const float v = std::clamp(static_cast<float>(tx - 64) / 348.0f, 0.0f, 1.0f);
                g_ovl.status.musicVolume = v;
                g_ovl.ipc.setMusicVolume(v);
                wasTouching_ = true;
                return true;
            }
            if (ty >= 490 && ty <= 556 && tx >= 56 && tx <= 420) {
                focusRow_ = RowGameVol;
                const float v = std::clamp(static_cast<float>(tx - 64) / 348.0f, 0.0f, 1.0f);
                g_ovl.status.gameVolume = v;
                g_ovl.ipc.setGameVolume(v);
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
            } else if (focusRow_ == RowFloatingLyric) {
                cycleLyricPos(dir);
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
            } else if (focusRow_ == RowFloatingLyric) {
                enterFloatingLyrics();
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
    void cycleLyricPos(int dir) {
        // Order: Top (1) -> Bottom (2) -> Hidden (0) -> Top (1)
        static constexpr folia::BgLyricPosition kOrder[3] = {
            folia::BgLyricPosition::Top,
            folia::BgLyricPosition::Bottom,
            folia::BgLyricPosition::Hidden,
        };
        int cur = 0;
        for (int i = 0; i < 3; ++i) {
            if (static_cast<std::uint8_t>(kOrder[i]) == g_ovl.status.lyricPosition) {
                cur = i;
                break;
            }
        }
        const auto next = kOrder[(cur + dir + 3) % 3];
        g_ovl.status.lyricPosition = static_cast<std::uint8_t>(next);
        g_ovl.ipc.setLyricPosition(next);
    }

    void enterFloatingLyrics() {
        auto pos = static_cast<folia::BgLyricPosition>(g_ovl.status.lyricPosition);
        if (pos == folia::BgLyricPosition::Hidden) {
            // If currently Hidden, switch to Top automatically when explicitly opening floating lyrics
            pos = folia::BgLyricPosition::Top;
            g_ovl.status.lyricPosition = static_cast<std::uint8_t>(pos);
            g_ovl.ipc.setLyricPosition(pos);
        }
        tsl::changeTo<FloatingLyricGui>(pos);
    }

    int focusRow_ = RowDeck;
    int deckSubIdx_ = 1; // 0=Prev, 1=Play/Pause, 2=Next, 3=ProgressBar
    bool wasTouching_ = false;
};

class FoliaOverlay final : public tsl::Overlay {
public:
    void initServices() override {
        g_ovl.connected = g_ovl.ipc.connect();
        if (g_ovl.connected) {
            g_ovl.ipc.getStatus(g_ovl.status);
        }
    }

    void exitServices() override {
        restoreMenuLayer();
        g_ovl.ipc.disconnect();
        g_ovl.connected = false;
    }

    void onShow() override {
        g_ovl.lastPoll = {};
        g_ovl.ensurePoll(0);
    }

    void onHide() override {
        restoreMenuLayer();
    }

    std::unique_ptr<tsl::Gui> loadInitialGui() override {
        return initially<FoliaMainGui>();
    }
};

} // namespace

int main(int argc, char** argv) {
    TeslaFPS = 30; // Crisp & super light on Switch CPU while playing games
    return tsl::loop<FoliaOverlay>(argc, argv);
}
