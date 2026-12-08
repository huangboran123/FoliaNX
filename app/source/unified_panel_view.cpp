#include "folia/app/unified_panel_view.hpp"
#include "folia/app/ui_theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace folia::app {
namespace {

constexpr const char* kTabLabels[5] = {"封面", "视效", "队列", "歌词", "账号"};

NVGcolor toNvg(const RgbColor& c, float a = 1.0f) {
    return nvgRGBAf(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f));
}

void setSans(NVGcontext* vg) {
    int id = nvgFindFont(vg, "sans");
    if (id >= 0) nvgFontFaceId(vg, id);
    else nvgFontFace(vg, "regular");
}

} // namespace

void UnifiedPanelRenderer::draw(NVGcontext* vg, float width, float height, float dtSec, FoliaAppController& app) {
    const float target = app.isPanelOpen() ? 1.0f : 0.0f;
    const float alpha = 1.0f - std::exp(-std::clamp(dtSec, 0.001f, 0.05f) * 14.0f);
    openAnim_ += (target - openAnim_) * alpha;
    if (openAnim_ < 0.01f) return;

    const auto pal = app.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const float panelW = 412.0f;
    const float panelH = std::min(560.0f, height - 138.0f);
    const float px = width - panelW - 24.0f;
    const float py = (height - 84.0f) - panelH * openAnim_;

    nvgSave(vg);
    nvgGlobalAlpha(vg, openAnim_);

    // Soft floating elevation shadow (especially crisp in Daylight mode!)
    NVGpaint sh = nvgBoxGradient(
        vg, px, py + 8.0f, panelW, panelH, 22.0f, 34.0f,
        ui.isDaylight ? nvgRGBA(15, 23, 42, 42) : nvgRGBA(0, 0, 0, 120),
        nvgRGBA(0, 0, 0, 0));
    nvgBeginPath(vg);
    nvgRect(vg, px - 36.0f, py - 24.0f, panelW + 72.0f, panelH + 72.0f);
    nvgFillPaint(vg, sh);
    nvgFill(vg);

    // Frosted glass PanelShell surface
    nvgBeginPath(vg);
    nvgRoundedRect(vg, px, py, panelW, panelH, 22.0f);
    nvgFillColor(vg, ui.panelBgStrong);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.borderStrong);
    nvgStrokeWidth(vg, 1.1f);
    nvgStroke(vg);

    // SongHeader (top 72px)
    const auto track = app.currentTrack();
    const float hdrX = px + 16.0f;
    const float hdrY = py + 14.0f;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, hdrX, hdrY, 48.0f, 48.0f, 10.0f);
    if (app.coverTextureHandle() > 0) {
        nvgFillPaint(vg, nvgImagePattern(vg, hdrX, hdrY, 48.0f, 48.0f, 0.0f, app.coverTextureHandle(), 1.0f));
    } else {
        nvgFillColor(vg, toNvg(pal.orbPrimary, 0.8f));
    }
    nvgFill(vg);

    setSans(vg);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    nvgFontSize(vg, 17.0f);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, hdrX + 60.0f, hdrY + 4.0f, track ? track->title.c_str() : "未在播放", nullptr);

    nvgFontSize(vg, 13.5f);
    nvgFillColor(vg, ui.textSecondary);
    nvgText(vg, hdrX + 60.0f, hdrY + 28.0f, track ? track->artist.c_str() : "选择歌曲开始沉浸聆听", nullptr);

    // Hairline divider (BODY_TOP_PX in Folia PanelShell.tsx)
    nvgBeginPath(vg);
    nvgRect(vg, px + 16.0f, py + 74.0f, panelW - 32.0f, 1.0f);
    nvgFillColor(vg, ui.divider);
    nvgFill(vg);

    // Tab body area
    const float bodyX = px + 16.0f;
    const float bodyY = py + 84.0f;
    const float bodyW = panelW - 32.0f;
    const float bodyH = panelH - 146.0f;

    switch (app.activePanelTab()) {
        case PanelTab::Cover:    drawCoverTab(vg, bodyX, bodyY, bodyW, bodyH, app); break;
        case PanelTab::Controls: drawControlsTab(vg, bodyX, bodyY, bodyW, bodyH, app); break;
        case PanelTab::Queue:    drawQueueTab(vg, bodyX, bodyY, bodyW, bodyH, app); break;
        case PanelTab::Lyrics:   drawLyricsTab(vg, bodyX, bodyY, bodyW, bodyH, app); break;
        case PanelTab::Account:  drawAccountTab(vg, bodyX, bodyY, bodyW, bodyH, app); break;
    }

    // Bottom TabDock segmented control (matching Folia TabDock.tsx)
    const float dockX = px + 14.0f;
    const float dockY = py + panelH - 50.0f;
    const float dockW = panelW - 28.0f;
    const float dockH = 36.0f;
    const float segW = dockW / 5.0f;

    nvgBeginPath(vg);
    nvgRoundedRect(vg, dockX, dockY, dockW, dockH, 12.0f);
    nvgFillColor(vg, ui.itemBg);
    nvgFill(vg);

    int activeTab = static_cast<int>(app.activePanelTab());
    for (int i = 0; i < 5; ++i) {
        float sx = dockX + segW * static_cast<float>(i);
        if (i == activeTab) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, sx + 3.0f, dockY + 3.0f, segW - 6.0f, dockH - 6.0f, 9.0f);
            nvgFillColor(vg, ui.isDaylight ? ui.pillActiveBg : toNvg(pal.accent, 0.85f));
            nvgFill(vg);
        }
        setSans(vg);
        nvgFontSize(vg, 13.5f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, i == activeTab ? nvgRGB(255, 255, 255) : ui.textSecondary);
        nvgText(vg, sx + segW * 0.5f, dockY + dockH * 0.5f, kTabLabels[i], nullptr);
    }

    nvgRestore(vg);
}

void UnifiedPanelRenderer::drawCoverTab(NVGcontext* vg, float x, float y, float w, float h, FoliaAppController& app) {
    const auto pal = app.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const float imgSize = std::min(w - 40.0f, h - 86.0f);
    const float ix = x + (w - imgSize) * 0.5f;
    const float iy = y + 8.0f;

    if (ui.isDaylight) {
        NVGpaint sh = nvgBoxGradient(vg, ix, iy + 6.0f, imgSize, imgSize, 18.0f, 22.0f,
                                     nvgRGBA(15, 23, 42, 34), nvgRGBA(15, 23, 42, 0));
        nvgBeginPath(vg);
        nvgRect(vg, ix - 24.0f, iy - 12.0f, imgSize + 48.0f, imgSize + 44.0f);
        nvgFillPaint(vg, sh);
        nvgFill(vg);
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, ix, iy, imgSize, imgSize, 18.0f);
    if (app.coverTextureHandle() > 0) {
        nvgFillPaint(vg, nvgImagePattern(vg, ix, iy, imgSize, imgSize, 0.0f, app.coverTextureHandle(), 1.0f));
    } else {
        nvgFillColor(vg, toNvg(pal.orbSecondary, ui.isDaylight ? 0.50f : 0.65f));
    }
    nvgFill(vg);
    nvgStrokeColor(vg, ui.border);
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    auto stream = app.currentStreamSnapshot();
    auto lyrics = app.currentLyricsSnapshot();
    char meta[160];
    std::snprintf(meta, sizeof(meta), "音质: %s (%d kbps)  ·  歌词: %s",
                  audioQualityLabel(stream.actualQuality), stream.bitrateKbps, lyrics.sourceLabel.c_str());

    setSans(vg);
    nvgFontSize(vg, 13.5f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
    nvgFillColor(vg, ui.textSecondary);
    nvgText(vg, x + w * 0.5f, iy + imgSize + 18.0f, meta, nullptr);
}

void UnifiedPanelRenderer::drawControlsTab(NVGcontext* vg, float x, float y, float w, float /*h*/, FoliaAppController& app) {
    const auto pal = app.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto dsp = app.audio().getDspParams();

    struct Row { std::string label; std::string value; };
    const bool isCustomBg = (app.backgroundStyle() == BackgroundStyle::Custom);
    std::vector<Row> rows = {
        {"歌词舞台主题", visualizerStyleName(app.visualizerStyle())},
        {"动态背景着色器", backgroundStyleName(app.backgroundStyle())},
        {isCustomBg ? "重载自定义壁纸" : "漫游纸面滤镜",
         isCustomBg ? app.customBackgroundLabel() : nomandEffectName(app.nomandEffect())},
        {"偏好音质", audioQualityLabel(app.preferredQuality())},
        {"复古黑胶底噪", dsp.vinylNoise > 0.05f ? "开启 (35%)" : "关闭"},
        {"大堂空间混响", dsp.reverbMix > 0.05f ? "开启 (30%)" : "关闭"},
        {"磁带轻微抖动", dsp.tapeWow > 0.05f ? "开启 (25%)" : "关闭"},
        {"10 段均衡器 EQ", dsp.eqEnabled ? "已启用" : "关闭"},
        {"掌机暗屏省电听歌", app.isScreenOffMode() ? "已熄屏 [-]" : "亮屏 (按 - 熄屏)"},
    };

    const float rowH = 38.0f;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        float ry = y + static_cast<float>(i) * (rowH + 4.0f);
        bool sel = (selectedItem_ % static_cast<int>(rows.size())) == i;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, ry, w, rowH, 10.0f);
        nvgFillColor(vg, sel ? ui.itemActiveBg : ui.itemBg);
        nvgFill(vg);
        if (sel && ui.isDaylight) {
            nvgStrokeColor(vg, ui.accent);
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);
        }

        setSans(vg);
        nvgFontSize(vg, 14.5f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, x + 14.0f, ry + rowH * 0.5f, rows[i].label.c_str(), nullptr);

        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.accent);
        nvgText(vg, x + w - 14.0f, ry + rowH * 0.5f, rows[i].value.c_str(), nullptr);
    }
}

void UnifiedPanelRenderer::drawQueueTab(NVGcontext* vg, float x, float y, float w, float h, FoliaAppController& app) {
    const auto pal = app.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto queue = app.queueSnapshot();
    const int curIdx = app.queueIndex();

    if (queue.empty()) {
        setSans(vg);
        nvgFontSize(vg, 15.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, x + w * 0.5f, y + h * 0.5f, "播放队列为空", nullptr);
        return;
    }

    const float rowH = 48.0f;
    const int maxVisible = std::max(1, static_cast<int>(h / (rowH + 4.0f)));
    int start = std::max(0, selectedItem_ - maxVisible / 2);

    for (int i = start; i < static_cast<int>(queue.size()) && (i - start) < maxVisible; ++i) {
        float ry = y + static_cast<float>(i - start) * (rowH + 4.0f);
        bool sel = (i == selectedItem_);
        bool playing = (i == curIdx);

        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, ry, w, rowH, 10.0f);
        nvgFillColor(vg, sel ? ui.itemActiveBg : (playing ? ui.itemAltBg : ui.itemBg));
        nvgFill(vg);

        setSans(vg);
        nvgFontSize(vg, 14.5f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFillColor(vg, playing ? ui.accent : ui.textPrimary);
        nvgText(vg, x + 12.0f, ry + 7.0f, queue[i].title.c_str(), nullptr);

        nvgFontSize(vg, 12.0f);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, x + 12.0f, ry + 27.0f, queue[i].artist.c_str(), nullptr);
    }
}

void UnifiedPanelRenderer::drawLyricsTab(NVGcontext* vg, float x, float y, float w, float /*h*/, FoliaAppController& app) {
    const auto pal = app.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto doc = app.currentLyricsSnapshot();

    char offsetBuf[64];
    std::snprintf(offsetBuf, sizeof(offsetBuf), "%+d ms", app.lyricOffsetMs());

    struct Row { std::string label; std::string val; };
    std::vector<Row> rows = {
        {"当前歌词来源", doc.sourceLabel.empty() ? "无" : doc.sourceLabel},
        {"逐字时间轴", doc.hasWordTiming ? "已启用 (Karaoke)" : "逐行同步"},
        {"歌词提前 100ms", offsetBuf},
        {"歌词延后 100ms", offsetBuf},
        {"重置时间偏移", "0 ms"},
    };

    const float rowH = 46.0f;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        float ry = y + static_cast<float>(i) * (rowH + 6.0f);
        bool sel = (selectedItem_ % static_cast<int>(rows.size())) == i;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, ry, w, rowH, 10.0f);
        nvgFillColor(vg, sel ? ui.itemActiveBg : ui.itemBg);
        nvgFill(vg);

        setSans(vg);
        nvgFontSize(vg, 14.5f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, x + 14.0f, ry + rowH * 0.5f, rows[i].label.c_str(), nullptr);

        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.accent);
        nvgText(vg, x + w - 14.0f, ry + rowH * 0.5f, rows[i].val.c_str(), nullptr);
    }
}

void UnifiedPanelRenderer::drawAccountTab(NVGcontext* vg, float x, float y, float w, float /*h*/, FoliaAppController& app) {
    const auto pal = app.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto ncm = app.neteaseAccount();
    const auto qq = app.qqAccount();
    const auto nav = app.navidromeAccount();
    const auto qr = app.qrSessionSnapshot();

    setSans(vg);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    nvgFontSize(vg, 15.5f);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, x + 4.0f, y + 4.0f, "多平台原生直连账号", nullptr);

    const bool showingQr = (app.qrTextureHandle() > 0) &&
        (qr.provider != QrLoginProvider::None) &&
        (qr.status == QrLoginStatus::WaitingScan || qr.status == QrLoginStatus::WaitingConfirm);

    if (showingQr) {
        const char* providerTitle = (qr.provider == QrLoginProvider::Netease) ? "网易云音乐 · 扫码登录"
            : (qr.provider == QrLoginProvider::QqMobile ? "QQ 音乐 · 手机 QQ 扫码" : "QQ 音乐 · 手机微信扫码");
        nvgFontSize(vg, 13.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, x + w * 0.5f, y + 28.0f, providerTitle, nullptr);

        const float qrSize = 186.0f;
        const float pad = 10.0f;
        const float boxSize = qrSize + pad * 2.0f;
        const float bx = x + (w - boxSize) * 0.5f;
        const float by = y + 50.0f;
        nvgBeginPath(vg);
        nvgRoundedRect(vg, bx, by, boxSize, boxSize, 14.0f);
        nvgFillColor(vg, nvgRGB(255, 255, 255));
        nvgFill(vg);
        if (ui.isDaylight) {
            nvgStrokeColor(vg, ui.borderStrong);
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);
        }

        nvgBeginPath(vg);
        nvgRect(vg, bx + pad, by + pad, qrSize, qrSize);
        nvgFillPaint(vg, nvgImagePattern(vg, bx + pad, by + pad, qrSize, qrSize, 0.0f, app.qrTextureHandle(), 1.0f));
        nvgFill(vg);

        nvgFontSize(vg, 13.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
        nvgFillColor(vg, ui.accent);
        nvgText(vg, x + w * 0.5f, by + boxSize + 10.0f, qr.message.c_str(), nullptr);

        // Cancel QR button
        const float cancelY = by + boxSize + 38.0f;
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x + 28.0f, cancelY, w - 56.0f, 38.0f, 10.0f);
        nvgFillColor(vg, ui.itemAltBg);
        nvgFill(vg);
        nvgFontSize(vg, 13.5f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, x + w * 0.5f, cancelY + 19.0f, "取消扫码 [A]", nullptr);
        return;
    }

    struct AccRow {
        std::string title;
        std::string sub;
        std::string action;
        bool active = false;
    };
    std::vector<AccRow> rows = {
        {
            "网易云音乐",
            ncm.loggedIn ? (ncm.nickname + " · " + ncm.statusText) : ncm.statusText,
            ncm.loggedIn ? "退出" : "扫码登录",
            ncm.loggedIn
        },
        {
            "QQ 音乐 (QQ 扫码)",
            qq.loggedIn ? (qq.nickname + " · " + qq.statusText) : qq.statusText,
            qq.loggedIn ? "退出" : "QQ 扫码",
            qq.loggedIn
        },
        {
            "QQ 音乐 (微信扫码)",
            qq.loggedIn ? "已登录，点击可重新微信扫码" : "使用手机微信扫码授权 QQ 音乐",
            "微信扫码",
            false
        },
        {
            "Navidrome 与账号中心",
            nav.loggedIn ? (nav.nickname + " · " + nav.statusText) : "配置自建库 / Cookie 登录 / 偏好",
            "前往设置",
            nav.loggedIn
        },
    };

    const float rowH = 62.0f;
    const float stride = 72.0f;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        float ry = y + 36.0f + static_cast<float>(i) * stride;
        bool sel = (selectedItem_ % static_cast<int>(rows.size())) == i;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, ry, w, rowH, 12.0f);
        nvgFillColor(vg, sel ? ui.itemActiveBg : ui.itemBg);
        nvgFill(vg);
        nvgStrokeColor(vg, rows[i].active ? ui.accent : ui.border);
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);

        nvgFontSize(vg, 14.5f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, x + 14.0f, ry + 11.0f, rows[i].title.c_str(), nullptr);

        nvgFontSize(vg, 11.8f);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, x + 14.0f, ry + 34.0f, rows[i].sub.c_str(), nullptr);

        // Right action badge
        const float badgeW = 78.0f;
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x + w - badgeW - 10.0f, ry + 16.0f, badgeW, 30.0f, 15.0f);
        nvgFillColor(vg, ui.isDaylight
            ? (sel ? ui.accent : nvgRGBAf(ui.accent.r, ui.accent.g, ui.accent.b, 0.84f))
            : toNvg(pal.accent, sel ? 0.85f : 0.42f));
        nvgFill(vg);
        nvgFontSize(vg, 12.5f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.onAccent);
        nvgText(vg, x + w - badgeW * 0.5f - 10.0f, ry + 31.0f, rows[i].action.c_str(), nullptr);
    }
}

void UnifiedPanelRenderer::moveFocus(int delta, FoliaAppController& app) {
    const int prev = selectedItem_;
    int maxIdx = 8;
    if (app.activePanelTab() == PanelTab::Queue) {
        auto q = app.queueSnapshot();
        maxIdx = q.empty() ? 0 : static_cast<int>(q.size()) - 1;
    } else if (app.activePanelTab() == PanelTab::Lyrics) {
        maxIdx = 4;
    } else if (app.activePanelTab() == PanelTab::Account) {
        maxIdx = 3;
    } else if (app.activePanelTab() == PanelTab::Cover) {
        maxIdx = 0;
    }
    selectedItem_ = std::clamp(selectedItem_ + delta, 0, maxIdx);
    app.playUiSound(selectedItem_ != prev ? UiSound::FocusChange : UiSound::FocusError);
}

void UnifiedPanelRenderer::switchTab(int delta, FoliaAppController& app) {
    int cur = static_cast<int>(app.activePanelTab());
    cur = (cur + delta) % 5;
    if (cur < 0) cur += 5;
    app.setActivePanelTab(static_cast<PanelTab>(cur));
    selectedItem_ = 0;
    app.playUiSound(UiSound::TabSwitch);
}

void UnifiedPanelRenderer::activateFocused(FoliaAppController& app) {
    switch (app.activePanelTab()) {
        case PanelTab::Controls: {
            int row = selectedItem_ % 9;
            DspParams dsp = app.audio().getDspParams();
            if (row == 0) { app.cycleVisualizerStyle(1); app.playUiSound(UiSound::SliderTick); }
            else if (row == 1) { app.cycleBackgroundStyle(); app.playUiSound(UiSound::SliderTick); }
            else if (row == 2) {
                if (app.backgroundStyle() == BackgroundStyle::Custom) {
                    app.reloadCustomBackgroundAsync(true);
                    app.playUiSound(UiSound::Click);
                } else {
                    app.cycleNomandEffect();
                    app.playUiSound(UiSound::SliderTick);
                }
            }
            else if (row == 3) { app.cycleAudioQuality(); app.playUiSound(UiSound::Click); }
            else if (row == 4) { dsp.vinylNoise = dsp.vinylNoise > 0.05f ? 0.0f : 0.35f; app.audio().setDspParams(dsp); app.playUiSound(UiSound::Click); }
            else if (row == 5) { dsp.reverbMix = dsp.reverbMix > 0.05f ? 0.0f : 0.30f; app.audio().setDspParams(dsp); app.playUiSound(UiSound::Click); }
            else if (row == 6) { dsp.tapeWow = dsp.tapeWow > 0.05f ? 0.0f : 0.25f; app.audio().setDspParams(dsp); app.playUiSound(UiSound::Click); }
            else if (row == 7) {
                dsp.eqEnabled = !dsp.eqEnabled;
                dsp.eqBandsDb = {2.0f, 1.5f, 0.5f, 0.0f, -0.5f, 0.5f, 1.5f, 2.0f, 2.5f, 2.0f};
                app.audio().setDspParams(dsp);
                app.playUiSound(UiSound::Click);
            } else if (row == 8) {
                app.playUiSound(UiSound::Click);
                app.setScreenOffMode(!app.isScreenOffMode());
            }
            break;
        }
        case PanelTab::Queue: {
            auto q = app.queueSnapshot();
            if (selectedItem_ >= 0 && selectedItem_ < static_cast<int>(q.size())) {
                app.playUiSound(UiSound::Click);
                app.playQueue(q, selectedItem_);
            } else {
                app.playUiSound(UiSound::FocusError);
            }
            break;
        }
        case PanelTab::Lyrics: {
            int row = selectedItem_ % 5;
            if (row == 2) { app.adjustLyricOffsetMs(-100); app.playUiSound(UiSound::SliderTick); }
            else if (row == 3) { app.adjustLyricOffsetMs(100); app.playUiSound(UiSound::SliderTick); }
            else if (row == 4) { app.adjustLyricOffsetMs(-app.lyricOffsetMs()); app.playUiSound(UiSound::Click); }
            else { app.playUiSound(UiSound::FocusError); }
            break;
        }
        case PanelTab::Account: {
            const auto qr = app.qrSessionSnapshot();
            const bool showingQr = (app.qrTextureHandle() > 0) &&
                (qr.provider != QrLoginProvider::None) &&
                (qr.status == QrLoginStatus::WaitingScan || qr.status == QrLoginStatus::WaitingConfirm);
            if (showingQr) {
                app.playUiSound(UiSound::Back);
                app.cancelQrLogin();
                break;
            }
            int row = selectedItem_ % 4;
            app.playUiSound(UiSound::Click);
            if (row == 0) {
                if (app.neteaseAccount().loggedIn) app.logoutNetease();
                else app.startNeteaseQrLoginAsync();
            } else if (row == 1) {
                if (app.qqAccount().loggedIn) app.logoutQq();
                else app.startQqQrLoginAsync();
            } else if (row == 2) {
                app.startWechatQrLoginAsync();
            } else if (row == 3) {
                app.setPanelOpen(false);
                app.setSurface(AppSurface::Home);
                app.setHomeGroup(HomeGroup::Settings);
            }
            break;
        }
        default:
            app.playUiSound(UiSound::Click);
            break;
    }
}

bool UnifiedPanelRenderer::handleTouch(float px, float py, float width, float height, FoliaAppController& app) {
    if (!app.isPanelOpen()) return false;
    const float panelW = 412.0f;
    const float panelH = std::min(560.0f, height - 138.0f);
    const float left = width - panelW - 24.0f;
    const float top = (height - 84.0f) - panelH;
    if (px < left || px > left + panelW || py < top || py > top + panelH) return false;

    // TabDock hit test
    const float dockY = top + panelH - 50.0f;
    if (py >= dockY && py <= dockY + 36.0f) {
        int tab = std::clamp(static_cast<int>((px - (left + 14.0f)) / ((panelW - 28.0f) / 5.0f)), 0, 4);
        if (static_cast<int>(app.activePanelTab()) != tab) {
            app.setActivePanelTab(static_cast<PanelTab>(tab));
            selectedItem_ = 0;
            app.playUiSound(UiSound::TabSwitch);
        } else {
            app.playUiSound(UiSound::FocusChange);
        }
        return true;
    }

    // Body hit test (matches exact per-tab row stride & scroll offset)
    const float bodyY = top + 84.0f;
    const float bodyH = panelH - 146.0f;
    if (py >= bodyY && py < dockY) {
        const float relY = py - bodyY;
        switch (app.activePanelTab()) {
            case PanelTab::Controls: {
                int row = static_cast<int>(relY / 42.0f);
                if (row >= 0 && row < 9) {
                    selectedItem_ = row;
                    activateFocused(app);
                }
                break;
            }
            case PanelTab::Queue: {
                const float rowStep = 52.0f;
                const int maxVisible = std::max(1, static_cast<int>(bodyH / rowStep));
                const int start = std::max(0, selectedItem_ - maxVisible / 2);
                int idx = start + static_cast<int>(relY / rowStep);
                auto q = app.queueSnapshot();
                if (idx >= 0 && idx < static_cast<int>(q.size())) {
                    selectedItem_ = idx;
                    activateFocused(app);
                }
                break;
            }
            case PanelTab::Lyrics: {
                int row = static_cast<int>(relY / 52.0f);
                if (row >= 0 && row < 5) {
                    selectedItem_ = row;
                    activateFocused(app);
                }
                break;
            }
            case PanelTab::Account: {
                const auto qr = app.qrSessionSnapshot();
                const bool showingQr = (app.qrTextureHandle() > 0) &&
                    (qr.provider != QrLoginProvider::None) &&
                    (qr.status == QrLoginStatus::WaitingScan || qr.status == QrLoginStatus::WaitingConfirm);
                if (showingQr) {
                    if (relY >= 285.0f && relY <= 345.0f) {
                        app.playUiSound(UiSound::Back);
                        app.cancelQrLogin();
                    }
                } else if (relY >= 36.0f) {
                    int row = static_cast<int>((relY - 36.0f) / 72.0f);
                    if (row >= 0 && row < 4) {
                        selectedItem_ = row;
                        activateFocused(app);
                    }
                }
                break;
            }
            default:
                break;
        }
        return true;
    }
    return true;
}

} // namespace folia::app
