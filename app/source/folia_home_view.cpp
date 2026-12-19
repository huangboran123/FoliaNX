#include "folia/app/folia_home_view.hpp"
#include "folia/app/ui_theme.hpp"
#include "folia/audio_cache.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace folia::app {
namespace {

constexpr float kPi = 3.14159265358979323846f;

float smoothstep01(float edge0, float edge1, float x) {
    if (std::abs(edge1 - edge0) < 1e-6f) return (x >= edge1) ? 1.0f : 0.0f;
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

NVGcolor toNvg(const RgbColor& c, float a = 1.0f) {
    return nvgRGBAf(c.r, c.g, c.b, std::clamp(a, 0.0f, 1.0f));
}

void setSans(NVGcontext* vg) {
    int id = nvgFindFont(vg, "sans");
    if (id >= 0) nvgFontFaceId(vg, id);
    else nvgFontFace(vg, "regular");
}

std::string fmtDuration(double sec) {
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
    if (i < s.size()) return s.substr(0, i) + "…";
    return s;
}

std::string firstUtf8Char(const std::string& s) {
    std::size_t pos = s.find_first_not_of(" \t\r\n");
    if (pos == std::string::npos) return {};
    unsigned char c = static_cast<unsigned char>(s[pos]);
    std::size_t step = 1;
    if ((c & 0xE0) == 0xC0) step = 2;
    else if ((c & 0xF0) == 0xE0) step = 3;
    else if ((c & 0xF8) == 0xF0) step = 4;
    if (pos + step > s.size()) step = s.size() - pos;
    return s.substr(pos, step);
}

// Pure NanoVG vector UI icons (100% immune to font glyph gaps / tofu boxes)
void drawGridIcon(NVGcontext* vg, float cx, float cy, float size, NVGcolor col) {
    const float gap = size * 0.16f;
    const float cell = (size - gap) * 0.5f;
    const float x0 = cx - size * 0.5f;
    const float y0 = cy - size * 0.5f;
    const float rad = std::max(1.2f, cell * 0.28f);
    nvgFillColor(vg, col);
    for (int r = 0; r < 2; ++r) {
        for (int c = 0; c < 2; ++c) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x0 + c * (cell + gap), y0 + r * (cell + gap), cell, cell, rad);
            nvgFill(vg);
        }
    }
}

void drawPlayIcon(NVGcontext* vg, float cx, float cy, float size, NVGcolor col) {
    const float hw = size * 0.42f;
    const float hh = size * 0.50f;
    const float shift = size * 0.08f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx - hw + shift, cy - hh);
    nvgLineTo(vg, cx + hw + shift, cy);
    nvgLineTo(vg, cx - hw + shift, cy + hh);
    nvgClosePath(vg);
    nvgFillColor(vg, col);
    nvgFill(vg);
}

void drawPauseIcon(NVGcontext* vg, float cx, float cy, float size, NVGcolor col) {
    const float barW = size * 0.27f;
    const float barH = size * 0.86f;
    const float gap = size * 0.24f;
    const float rad = barW * 0.42f;
    nvgFillColor(vg, col);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, cx - gap * 0.5f - barW, cy - barH * 0.5f, barW, barH, rad);
    nvgFill(vg);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, cx + gap * 0.5f, cy - barH * 0.5f, barW, barH, rad);
    nvgFill(vg);
}

void drawChevronIcon(NVGcontext* vg, float cx, float cy, float size, bool pointRight, NVGcolor col, float strokeW = 2.0f) {
    const float hw = size * 0.26f;
    const float hh = size * 0.46f;
    const float s = pointRight ? 1.0f : -1.0f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx - s * hw, cy - hh);
    nvgLineTo(vg, cx + s * hw, cy);
    nvgLineTo(vg, cx - s * hw, cy + hh);
    nvgStrokeColor(vg, col);
    nvgStrokeWidth(vg, strokeW);
    nvgLineCap(vg, NVG_ROUND);
    nvgLineJoin(vg, NVG_ROUND);
    nvgStroke(vg);
}

void drawCheckIcon(NVGcontext* vg, float cx, float cy, float size, NVGcolor col) {
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx - size * 0.42f, cy + size * 0.02f);
    nvgLineTo(vg, cx - size * 0.12f, cy + size * 0.34f);
    nvgLineTo(vg, cx + size * 0.44f, cy - size * 0.32f);
    nvgStrokeColor(vg, col);
    nvgStrokeWidth(vg, 2.2f);
    nvgLineCap(vg, NVG_ROUND);
    nvgLineJoin(vg, NVG_ROUND);
    nvgStroke(vg);
}

void drawBackArrowIcon(NVGcontext* vg, float cx, float cy, float size, NVGcolor col) {
    const float hw = size * 0.44f;
    const float hh = size * 0.36f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx + hw, cy);
    nvgLineTo(vg, cx - hw, cy);
    nvgMoveTo(vg, cx - hw + hh, cy - hh);
    nvgLineTo(vg, cx - hw, cy);
    nvgLineTo(vg, cx - hw + hh, cy + hh);
    nvgStrokeColor(vg, col);
    nvgStrokeWidth(vg, 1.8f);
    nvgLineCap(vg, NVG_ROUND);
    nvgLineJoin(vg, NVG_ROUND);
    nvgStroke(vg);
}

void drawSearchIcon(NVGcontext* vg, float cx, float cy, float size, NVGcolor col) {
    const float r = size * 0.34f;
    const float ox = cx - size * 0.10f;
    const float oy = cy - size * 0.10f;
    nvgBeginPath(vg);
    nvgCircle(vg, ox, oy, r);
    nvgMoveTo(vg, ox + r * 0.72f, oy + r * 0.72f);
    nvgLineTo(vg, cx + size * 0.42f, cy + size * 0.42f);
    nvgStrokeColor(vg, col);
    nvgStrokeWidth(vg, 1.65f);
    nvgLineCap(vg, NVG_ROUND);
    nvgStroke(vg);
}

void drawKeycapBadge(NVGcontext* vg, float cx, float cy, float w, float h, const char* label, const UiTokens& ui) {
    nvgBeginPath(vg);
    nvgRoundedRect(vg, cx - w * 0.5f, cy - h * 0.5f, w, h, 6.0f);
    nvgFillColor(vg, ui.keycapBg);
    nvgFill(vg);
    setSans(vg);
    nvgFontSize(vg, 10.5f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, ui.keycapText);
    nvgText(vg, cx, cy + 0.5f, label, nullptr);
}

// Shared exact layout geometry for Home Top Navigation (5 direct proportional tabs: NetEase / QQ / Local / Navidrome / Settings)
struct TopNavLayout {
    static constexpr int kTabCount = 5;
    static constexpr float kTabWidths[kTabCount] = {92.0f, 92.0f, 70.0f, 104.0f, 70.0f};
    static constexpr float kTrayPad = 4.0f;
    static constexpr float kTrayH = 38.0f;
    static constexpr float kTrayY = 18.0f;
    float trayX = 0.0f;
    float trayW = 0.0f;
    float tabX[kTabCount]{};
    float searchX = 0.0f;
    float searchW = 186.0f;

    explicit TopNavLayout(float viewWidth) {
        float sum = 0.0f;
        for (int i = 0; i < kTabCount; ++i) sum += kTabWidths[i];
        trayW = sum + kTrayPad * 2.0f;
        trayX = (viewWidth - trayW) * 0.5f;
        float cur = trayX + kTrayPad;
        for (int i = 0; i < kTabCount; ++i) {
            tabX[i] = cur;
            cur += kTabWidths[i];
        }
        searchX = viewWidth - searchW - 32.0f;
    }
};

// Shared exact layout geometry for Second-Tier Sub-Navigation (GridMap toggle + Online sub-tabs)
struct SubTabLayout {
    static constexpr float kBarH = 30.0f;
    static constexpr float kBarY = 66.0f;
    static constexpr float kPad = 3.0f;
    static constexpr float kGridW = 94.0f;
    static constexpr float kDivGap = 11.0f;
    static constexpr float kSubW = 68.0f;
    bool isOnline = false;
    float barX = 0.0f;
    float barW = 0.0f;
    float gridX = 0.0f;
    float divX = 0.0f;
    float subX[3]{};

    SubTabLayout(float viewWidth, bool online) : isOnline(online) {
        barW = online ? (kPad * 2.0f + kGridW + kDivGap + kSubW * 3.0f) : (kPad * 2.0f + kGridW + 4.0f);
        barX = (viewWidth - barW) * 0.5f;
        gridX = barX + kPad;
        divX = gridX + kGridW + kDivGap * 0.5f;
        for (int i = 0; i < 3; ++i) {
            subX[i] = gridX + kGridW + kDivGap + static_cast<float>(i) * kSubW;
        }
    }
};

} // namespace

FoliaRootView::FoliaRootView(FoliaAppController& app)
    : app_(app)
    , lastTick_(std::chrono::steady_clock::now())
    , lastObservedSurface_(app.currentSurface())
    , stageMix_(app.currentSurface() == AppSurface::Stage ? 1.0f : 0.0f) {
    setFocusable(true);
    setWidthPercentage(100.0f);
    setHeightPercentage(100.0f);

    registerControllerActions();

#if defined(__SWITCH__)
    // Direct libnx 1280x720 touchscreen read bypasses Borealis docked windowScale/1.5 shrink bug.
    hidInitializeTouchScreen();
#else
    addGestureRecognizer(new brls::TapGestureRecognizer([this](brls::TapGestureStatus status, brls::Sound* /*sound*/) {
        if (status.state == brls::GestureState::END) {
            if (app_.isScreenOffMode()) {
                app_.setScreenOffMode(false);
                return;
            }
            wakeChrome();
            handleTouchPoint(status.position.x, status.position.y);
        }
    }));
#endif
}

void FoliaRootView::openSearchKeyboard() {
    SourceId targetSrc = (app_.homeGroup() == HomeGroup::Local) ? SourceId::Local
        : (app_.homeGroup() == HomeGroup::Navidrome ? SourceId::Navidrome : app_.activeOnlineSource());
    brls::Application::getImeManager()->openForText([this, targetSrc](std::string text) {
        if (!text.empty()) {
            app_.setSurface(AppSurface::Home);
            selectedDetailTrackIdx_ = 0;
            app_.searchAsync(targetSrc, text);
        }
    }, std::string("搜索 ") + sourceDisplayName(targetSrc), "输入歌名、歌手或专辑", 64, "");
}

void FoliaRootView::pollDirectTouch(float width, float height) {
#if defined(__SWITCH__)
    HidTouchScreenState ts{};
    const bool hasTouch = (hidGetTouchScreenStates(&ts, 1) > 0 && ts.count > 0);
    if (hasTouch) {
        const float px = static_cast<float>(ts.touches[0].x) * (width / 1280.0f);
        const float py = static_cast<float>(ts.touches[0].y) * (height / 720.0f);

        if (!touchActive_) {
            touchActive_ = true;
            touchDragged_ = false;
            touchStartX_ = px;
            touchStartY_ = py;
            touchLastX_ = px;
            touchLastY_ = py;
            rippleX_ = px;
            rippleY_ = py;
            rippleTimer_ = 0.22f;
            if (app_.isScreenOffMode()) {
                app_.setScreenOffMode(false);
                touchDragged_ = true;
                return;
            }
            wakeChrome();
        } else {
            const float dx = px - touchStartX_;
            const float dy = py - touchStartY_;
            if (dx * dx + dy * dy > 22.0f * 22.0f) {
                touchDragged_ = true;
            }

            if (touchDragged_ && !app_.isPanelOpen() && !switcherPopoverOpen_) {
                if (app_.currentSurface() == AppSurface::Stage) {
                    double ratio = 0.0;
                    if (stage_.hitTestProgressBar(px, py, width, height, ratio)) {
                        app_.seekAbsolute(ratio * app_.playbackDurationSec());
                        app_.playUiSound(UiSound::SliderTick, 0.7f);
                    }
                } else if (app_.homeGroup() != HomeGroup::Settings) {
                    if (app_.isCollectionDetailOpen()) {
                        const float stepDy = py - touchLastY_;
                        if (std::abs(stepDy) >= 34.0f) {
                            auto tracks = app_.detailTracksSnapshot();
                            if (!tracks.empty()) {
                                int delta = (stepDy > 0.0f) ? -1 : 1;
                                const int prev = selectedDetailTrackIdx_;
                                selectedDetailTrackIdx_ = std::clamp(
                                    selectedDetailTrackIdx_ + delta, 0, static_cast<int>(tracks.size()) - 1);
                                if (selectedDetailTrackIdx_ != prev) app_.playUiSound(UiSound::FocusChange);
                            }
                            touchLastY_ = py;
                        }
                    } else if (app_.isGridMapOpen()) {
                        const float stepDy = py - touchLastY_;
                        if (std::abs(stepDy) >= 48.0f) {
                            auto cards = app_.homeCardsSnapshot();
                            int maxRows = std::max(0, (static_cast<int>(cards.size()) + 3) / 4 - 2);
                            int delta = (stepDy > 0.0f) ? -1 : 1;
                            const int prev = gridMapScrollRow_;
                            gridMapScrollRow_ = std::clamp(gridMapScrollRow_ + delta, 0, maxRows);
                            if (gridMapScrollRow_ != prev) app_.playUiSound(UiSound::FocusChange);
                            touchLastY_ = py;
                        }
                    } else {
                        // Horizontal CoverFlow swipe!
                        const float stepDx = px - touchLastX_;
                        if (std::abs(stepDx) >= 72.0f) {
                            auto cards = app_.homeCardsSnapshot();
                            if (!cards.empty()) {
                                int delta = (stepDx > 0.0f) ? -1 : 1;
                                const int prev = focusedCardIdx_;
                                focusedCardIdx_ = std::clamp(
                                    focusedCardIdx_ + delta, 0, static_cast<int>(cards.size()) - 1);
                                app_.playUiSound(focusedCardIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
                            }
                            touchLastX_ = px;
                        }
                    }
                }
            } else if (!touchDragged_) {
                touchLastX_ = px;
                touchLastY_ = py;
            }
        }
    } else if (touchActive_) {
        touchActive_ = false;
        if (!touchDragged_) {
            wakeChrome();
            handleTouchPoint(touchLastX_, touchLastY_);
        }
    }
#else
    (void)width;
    (void)height;
#endif
}

void FoliaRootView::wakeChrome() {
    chromeIdleSec_ = 0.0f;
}

int FoliaRootView::activeTopTabIndex() const {
    switch (app_.homeGroup()) {
        case HomeGroup::Online:
            return (app_.activeOnlineSource() == SourceId::QQ) ? 1 : 0;
        case HomeGroup::Local:
            return 2;
        case HomeGroup::Navidrome:
            return 3;
        case HomeGroup::Settings:
            return 4;
    }
    return 0;
}

void FoliaRootView::selectTopTabIndex(int idx) {
    const int prev = activeTopTabIndex();
    const int wrapped = ((idx % TopNavLayout::kTabCount) + TopNavLayout::kTabCount) % TopNavLayout::kTabCount;
    switcherPopoverOpen_ = false;
    if (wrapped == 0) {
        app_.setActiveOnlineSource(SourceId::Netease);
        app_.setHomeGroup(HomeGroup::Online);
    } else if (wrapped == 1) {
        app_.setActiveOnlineSource(SourceId::QQ);
        app_.setHomeGroup(HomeGroup::Online);
    } else if (wrapped == 2) {
        app_.setHomeGroup(HomeGroup::Local);
    } else if (wrapped == 3) {
        app_.setHomeGroup(HomeGroup::Navidrome);
    } else {
        app_.setHomeGroup(HomeGroup::Settings);
    }
    focusedCardIdx_ = 0;
    carouselPos_ = 0.0f;
    gridMapScrollRow_ = 0;
    app_.playUiSound(wrapped != prev ? UiSound::TabSwitch : UiSound::FocusChange);
}

void FoliaRootView::activateSwitcherRow(int row) {
    switcherPopoverOpen_ = false;
    if (row == 0) {
        selectTopTabIndex(0);
    } else if (row == 1) {
        selectTopTabIndex(1);
    } else if (row == 2) {
        settingsCategoryIdx_ = (app_.activeOnlineSource() == SourceId::QQ) ? 1 : 0;
        settingsActionIdx_ = 0;
        focusOnSettingsNav_ = false;
        app_.setHomeGroup(HomeGroup::Settings);
        app_.playUiSound(UiSound::Click);
    }
}

void FoliaRootView::registerControllerActions() {
    auto wakeAndCheck = [this]() -> bool {
        if (app_.isScreenOffMode()) {
            app_.setScreenOffMode(false);
            return false;
        }
        wakeChrome();
        return true;
    };

    registerAction("确认", brls::BUTTON_A, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (switcherPopoverOpen_) {
            activateSwitcherRow(switcherFocusIdx_);
            return true;
        }
        if (app_.isPanelOpen()) {
            panel_.activateFocused(app_);
            return true;
        }
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.playUiSound(UiSound::Click);
            app_.togglePause();
            return true;
        }
        if (app_.homeGroup() == HomeGroup::Settings) {
            if (focusOnSettingsNav_) {
                focusOnSettingsNav_ = false;
                settingsActionIdx_ = 0;
                app_.playUiSound(UiSound::Click);
            } else {
                activateSettingsAction(settingsCategoryIdx_, settingsActionIdx_);
            }
            return true;
        }
        if (app_.isCollectionDetailOpen()) {
            auto tracks = app_.detailTracksSnapshot();
            if (selectedDetailTrackIdx_ >= 0 && selectedDetailTrackIdx_ < static_cast<int>(tracks.size())) {
                app_.playQueue(tracks, selectedDetailTrackIdx_);
                app_.setSurface(AppSurface::Stage);
            } else {
                app_.playUiSound(UiSound::FocusError);
            }
            return true;
        }
        auto cards = app_.homeCardsSnapshot();
        if (focusedCardIdx_ >= 0 && focusedCardIdx_ < static_cast<int>(cards.size())) {
            app_.playUiSound(UiSound::Click);
            selectedDetailTrackIdx_ = 0;
            app_.openCollectionAsync(cards[focusedCardIdx_]);
        } else {
            app_.playUiSound(UiSound::FocusError);
        }
        return true;
    }, true);

    registerAction("返回", brls::BUTTON_B, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (switcherPopoverOpen_) {
            switcherPopoverOpen_ = false;
            app_.playUiSound(UiSound::Back);
            return true;
        }
        if (app_.isPanelOpen()) {
            app_.setPanelOpen(false);
            app_.playUiSound(UiSound::Back);
            return true;
        }
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.setSurface(AppSurface::Home); // Triggers StageExit automatically
            return true;
        }
        if (app_.isCollectionDetailOpen()) {
            app_.closeCollectionDetail();
            app_.playUiSound(UiSound::Back);
            return true;
        }
        if (app_.isGridMapOpen()) {
            app_.setGridMapOpen(false);
            app_.playUiSound(UiSound::Back);
            return true;
        }
        return true;
    }, true);

    registerAction("悬浮面板", brls::BUTTON_Y, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        switcherPopoverOpen_ = false;
        const bool willOpen = !app_.isPanelOpen();
        app_.togglePanel();
        app_.playUiSound(willOpen ? UiSound::PanelOpen : UiSound::Back);
        return true;
    }, true);

    registerAction("搜索", brls::BUTTON_X, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        switcherPopoverOpen_ = false;
        app_.playUiSound(UiSound::Click);
        openSearchKeyboard();
        return true;
    }, true);

    registerAction("上", brls::BUTTON_NAV_UP, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (switcherPopoverOpen_) {
            switcherFocusIdx_ = (switcherFocusIdx_ + 2) % 3;
            app_.playUiSound(UiSound::FocusChange);
            return true;
        }
        if (app_.isPanelOpen()) {
            panel_.moveFocus(-1, app_);
            return true;
        }
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.adjustMasterVolume(0.05f);
            app_.playUiSound(UiSound::SliderTick, 0.75f);
            return true;
        }
        if (app_.homeGroup() == HomeGroup::Settings) {
            if (focusOnSettingsNav_) {
                const int prev = settingsCategoryIdx_;
                settingsCategoryIdx_ = std::max(0, settingsCategoryIdx_ - 1);
                settingsActionIdx_ = 0;
                app_.playUiSound(settingsCategoryIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            } else {
                const int prev = settingsActionIdx_;
                settingsActionIdx_ = std::max(0, settingsActionIdx_ - 1);
                app_.playUiSound(settingsActionIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            }
        } else if (app_.isCollectionDetailOpen()) {
            const int prev = selectedDetailTrackIdx_;
            selectedDetailTrackIdx_ = std::max(0, selectedDetailTrackIdx_ - 1);
            app_.playUiSound(selectedDetailTrackIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
        } else if (app_.isGridMapOpen()) {
            if (focusedCardIdx_ < 4) {
                app_.setGridMapOpen(false);
                app_.playUiSound(UiSound::Back);
            } else {
                focusedCardIdx_ = std::max(0, focusedCardIdx_ - 4);
                gridMapScrollRow_ = std::max(0, focusedCardIdx_ / 4 - 1);
                app_.playUiSound(UiSound::FocusChange);
            }
        } else {
            // On CoverFlow: Up opens All-Collections GridMap overview
            app_.setGridMapOpen(true);
            gridMapScrollRow_ = 0;
            app_.playUiSound(UiSound::PanelOpen);
        }
        return true;
    }, true, true);

    registerAction("下", brls::BUTTON_NAV_DOWN, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (switcherPopoverOpen_) {
            switcherFocusIdx_ = (switcherFocusIdx_ + 1) % 3;
            app_.playUiSound(UiSound::FocusChange);
            return true;
        }
        if (app_.isPanelOpen()) {
            panel_.moveFocus(1, app_);
            return true;
        }
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.adjustMasterVolume(-0.05f);
            app_.playUiSound(UiSound::SliderTick, 0.75f);
            return true;
        }
        if (app_.homeGroup() == HomeGroup::Settings) {
            if (focusOnSettingsNav_) {
                const int prev = settingsCategoryIdx_;
                settingsCategoryIdx_ = std::min(3, settingsCategoryIdx_ + 1);
                settingsActionIdx_ = 0;
                app_.playUiSound(settingsCategoryIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            } else {
                const int prev = settingsActionIdx_;
                int maxAct = std::max(1, settingsActionCount(settingsCategoryIdx_));
                settingsActionIdx_ = std::min(maxAct - 1, settingsActionIdx_ + 1);
                app_.playUiSound(settingsActionIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            }
        } else if (app_.isCollectionDetailOpen()) {
            auto tracks = app_.detailTracksSnapshot();
            if (!tracks.empty()) {
                const int prev = selectedDetailTrackIdx_;
                selectedDetailTrackIdx_ = std::min(static_cast<int>(tracks.size()) - 1, selectedDetailTrackIdx_ + 1);
                app_.playUiSound(selectedDetailTrackIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            } else {
                app_.playUiSound(UiSound::FocusError);
            }
        } else if (app_.isGridMapOpen()) {
            auto cards = app_.homeCardsSnapshot();
            if (!cards.empty()) {
                const int prev = focusedCardIdx_;
                focusedCardIdx_ = std::min(static_cast<int>(cards.size()) - 1, focusedCardIdx_ + 4);
                int maxRows = std::max(0, (static_cast<int>(cards.size()) + 3) / 4 - 2);
                gridMapScrollRow_ = std::clamp(focusedCardIdx_ / 4, 0, maxRows);
                app_.playUiSound(focusedCardIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            }
        } else {
            // On CoverFlow: Down opens controller-navigable Platform Switcher Popover
            switcherPopoverOpen_ = true;
            switcherFocusIdx_ = (app_.activeOnlineSource() == SourceId::QQ) ? 1 : 0;
            app_.playUiSound(UiSound::PanelOpen);
        }
        return true;
    }, true, true);

    registerAction("左", brls::BUTTON_NAV_LEFT, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (switcherPopoverOpen_) return true;
        if (app_.isPanelOpen()) {
            panel_.switchTab(-1, app_);
            return true;
        }
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.seekRelative(-5.0);
            app_.playUiSound(UiSound::SliderTick, 0.75f);
        } else if (app_.homeGroup() == HomeGroup::Settings) {
            const bool prev = focusOnSettingsNav_;
            focusOnSettingsNav_ = true;
            app_.playUiSound(!prev ? UiSound::FocusChange : UiSound::FocusError);
        } else if (!app_.isCollectionDetailOpen()) {
            const int prev = focusedCardIdx_;
            focusedCardIdx_ = std::max(0, focusedCardIdx_ - 1);
            app_.playUiSound(focusedCardIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
        }
        return true;
    }, true, true);

    registerAction("右", brls::BUTTON_NAV_RIGHT, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (switcherPopoverOpen_) return true;
        if (app_.isPanelOpen()) {
            panel_.switchTab(1, app_);
            return true;
        }
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.seekRelative(5.0);
            app_.playUiSound(UiSound::SliderTick, 0.75f);
        } else if (app_.homeGroup() == HomeGroup::Settings) {
            const bool prev = focusOnSettingsNav_;
            focusOnSettingsNav_ = false;
            app_.playUiSound(prev ? UiSound::FocusChange : UiSound::FocusError);
        } else if (!app_.isCollectionDetailOpen()) {
            auto cards = app_.homeCardsSnapshot();
            if (!cards.empty()) {
                const int prev = focusedCardIdx_;
                focusedCardIdx_ = std::min(static_cast<int>(cards.size()) - 1, focusedCardIdx_ + 1);
                app_.playUiSound(focusedCardIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            } else {
                app_.playUiSound(UiSound::FocusError);
            }
        }
        return true;
    }, true, true);

    registerAction("上一曲/左页签", brls::BUTTON_LB, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.playUiSound(UiSound::Click);
            app_.prevTrack();
        } else {
            selectTopTabIndex(activeTopTabIndex() - 1);
        }
        return true;
    }, true);

    registerAction("下一曲/右页签", brls::BUTTON_RB, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.playUiSound(UiSound::Click);
            app_.nextTrack();
        } else {
            selectTopTabIndex(activeTopTabIndex() + 1);
        }
        return true;
    }, true);

    registerAction("切换二级页签/主题", brls::BUTTON_LT, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (app_.currentSurface() == AppSurface::Stage) {
            app_.cycleVisualizerStyle(-1);
            app_.playUiSound(UiSound::SliderTick);
        } else if (app_.homeGroup() == HomeGroup::Online) {
            app_.setGridMapOpen(false);
            int cur = static_cast<int>(app_.onlineSubTab());
            int next = (cur + 1) % 3; // Playlists -> Recommend -> Albums
            app_.setOnlineSubTab(static_cast<OnlineSubTab>(next));
            focusedCardIdx_ = 0;
            carouselPos_ = 0.0f;
            app_.playUiSound(UiSound::TabSwitch);
        }
        return true;
    }, true);

    registerAction("进入舞台/切换主题", brls::BUTTON_RT, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (app_.currentSurface() == AppSurface::Home) {
            app_.setSurface(AppSurface::Stage); // Triggers StageEnter automatically
        } else {
            app_.cycleVisualizerStyle(1);
            app_.playUiSound(UiSound::SliderTick);
        }
        return true;
    }, true);

    registerAction("全部总览", brls::BUTTON_LSB, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (app_.currentSurface() == AppSurface::Home && app_.homeGroup() != HomeGroup::Settings && !app_.isCollectionDetailOpen()) {
            switcherPopoverOpen_ = false;
            const bool willOpen = !app_.isGridMapOpen();
            app_.toggleGridMap();
            gridMapScrollRow_ = 0;
            app_.playUiSound(willOpen ? UiSound::PanelOpen : UiSound::Back);
        }
        return true;
    }, true);

    registerAction("快速切换在线平台", brls::BUTTON_RSB, [this, wakeAndCheck](brls::View*) {
        if (!wakeAndCheck()) return true;
        if (app_.currentSurface() == AppSurface::Home) {
            const int nextOnlineIdx = (app_.activeOnlineSource() == SourceId::QQ) ? 0 : 1;
            selectTopTabIndex(nextOnlineIdx);
        }
        return true;
    }, true);

    registerAction("熄屏省电", brls::BUTTON_BACK, [this](brls::View*) {
        app_.playUiSound(UiSound::Click);
        app_.setScreenOffMode(!app_.isScreenOffMode());
        return true;
    }, true);

    registerAction("退出", brls::BUTTON_START, [](brls::View*) {
        brls::Application::quit();
        return true;
    }, true);
}

void FoliaRootView::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style /*style*/, brls::FrameContext* /*ctx*/) {
    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - lastTick_).count();
    lastTick_ = now;
    dt = std::clamp(dt, 0.001f, 0.05f);
    elapsedSec_ += dt;
    chromeIdleSec_ += dt;

    app_.tickOnUiThread(vg, dt);
    pollDirectTouch(width, height);
    if (rippleTimer_ > 0.0f) rippleTimer_ = std::max(0.0f, rippleTimer_ - dt);

    // Detect Home <-> Stage surface transitions and advance critically-damped spring
    const AppSurface targetSurface = app_.currentSurface();
    if (targetSurface != lastObservedSurface_) {
        lastObservedSurface_ = targetSurface;
        chromeIdleSec_ = 0.0f;
        if (targetSurface == AppSurface::Stage) {
            switcherPopoverOpen_ = false;
            stage_.onEnterStage();
            app_.playUiSound(UiSound::StageEnter);
        } else {
            app_.playUiSound(UiSound::StageExit);
        }
    }

    const float targetMix = (targetSurface == AppSurface::Stage) ? 1.0f : 0.0f;
    if (std::abs(targetMix - stageMix_) > 0.0008f || std::abs(stageMixVel_) > 0.002f) {
        // Exact analytical critically-damped harmonic spring:
        // lush ~0.46s bloom entering Stage, crisp ~0.40s glide returning Home, seamlessly interruptible mid-flight
        const float omega = (targetMix > 0.5f) ? 10.6f : 11.8f;
        const float x0 = stageMix_ - targetMix;
        const float v0 = stageMixVel_;
        const float expTerm = std::exp(-omega * dt);
        const float c1 = x0;
        const float c2 = v0 + omega * x0;
        stageMix_ = targetMix + (c1 + c2 * dt) * expTerm;
        stageMixVel_ = (v0 - omega * c2 * dt) * expTerm;
    } else {
        stageMix_ = targetMix;
        stageMixVel_ = 0.0f;
    }
    const float p = std::clamp(stageMix_, 0.0f, 1.0f);
    const bool inTransition = (p > 0.004f && p < 0.996f);
    const bool classicCoverFlight = inTransition
        && (app_.visualizerStyle() == VisualizerStyle::Classic)
        && (app_.coverTextureHandle() > 0);

    // 1. Continuous 60fps OpenGL Fluid background (skipped completely once settled in low-power Still mode)
    const auto palNow = app_.blendedPalette();
    const float targetStillBg = (app_.visualizerStyle() == VisualizerStyle::Still) ? p : 0.0f;
    stillBgMix_ += (targetStillBg - stillBgMix_) * (1.0f - std::exp(-dt * 11.0f));
    if (stillBgMix_ > 0.996f && targetStillBg > 0.996f) stillBgMix_ = 1.0f;
    if (stillBgMix_ < 0.004f && targetStillBg < 0.004f) stillBgMix_ = 0.0f;

    if (stillBgMix_ < 0.996f) {
        const float dim = palNow.isDaylight ? 1.0f : (0.60f + (0.94f - 0.60f) * p);
        const auto& softCov = app_.coverSoftRgba64();
        const auto& custBg = app_.customBgRgba();
        const bool hasCust = !custBg.empty() && app_.customBgWidth() > 0 && app_.customBgHeight() > 0;
        fluid_.render(
            vg, x, y, width, height,
            elapsedSec_, palNow, app_.playbackBands(),
            app_.backgroundStyle(), dim,
            softCov.size() == 64u * 64u * 4u ? softCov.data() : nullptr,
            app_.coverSoftRevision(),
            app_.nomandEffect(),
            hasCust ? custBg.data() : nullptr,
            app_.customBgWidth(),
            app_.customBgHeight(),
            app_.customBgRevision(),
            dt);
    }
    if (stillBgMix_ > 0.004f) {
        nvgSave(vg);
        nvgBeginPath(vg);
        nvgRect(vg, x, y, width, height);
        nvgFillColor(vg, nvgRGBAf(palNow.backdrop.r, palNow.backdrop.g, palNow.backdrop.b, stillBgMix_));
        nvgFill(vg);
        nvgRestore(vg);
    }

    // 2. Layered Home Surface (recedes softly in depth as Stage enters; glides forward on return)
    if (p < 0.996f) {
        drawHomeSurface(vg, width, height, dt, p, classicCoverFlight);
    }

    // 2.5 Delicate midpoint atmospheric veil separating Home and Stage typography cleanly
    if (inTransition) {
        const float midPulse = std::sin(p * kPi);
        nvgSave(vg);
        nvgBeginPath(vg);
        nvgRect(vg, 0.0f, 0.0f, width, height);
        if (palNow.isDaylight) {
            nvgFillColor(vg, nvgRGBA(248, 250, 255, static_cast<int>(midPulse * 56.0f)));
        } else {
            nvgFillColor(vg, nvgRGBA(6, 10, 20, static_cast<int>(midPulse * 46.0f)));
        }
        nvgFill(vg);
        nvgRestore(vg);
    }

    // 3. Layered Immersive Stage Surface (expands forward into presence on enter; settles down on exit)
    if (p > 0.004f) {
        const float chromeAlpha = app_.isPanelOpen() ? 1.0f : std::clamp(1.0f - (chromeIdleSec_ - 4.0f) * 0.7f, 0.0f, 1.0f);
        stage_.draw(vg, width, height, dt, elapsedSec_, app_, chromeAlpha, p, classicCoverFlight, fluid_.colorTextureId());
    }

    // 3.5 Shared-Element Hero Cover Flight (Bottom Dock circle <-> Classic Stage hero album art)
    if (classicCoverFlight) {
        drawSharedHeroCoverFlight(vg, width, height, p, palNow);
    }

    // 4. Render SwitcherPill quick platform popover if open (fades smoothly with Home)
    if (switcherPopoverOpen_ && p < 0.55f) {
        const float popAlpha = smoothstep01(0.55f, 0.0f, p);
        nvgSave(vg);
        homeLayerAlpha_ = popAlpha;
        nvgGlobalAlpha(vg, popAlpha);
        nvgTranslate(vg, 0.0f, 20.0f * (1.0f - popAlpha));
        drawSwitcherPopover(vg, width, height);
        nvgRestore(vg);
        homeLayerAlpha_ = 1.0f;
    }

    // 5. Render Folia UnifiedPanel overlay (available on both Home and Stage)
    panel_.draw(vg, width, height, dt, app_);

    // 6. Subtle visual touch feedback ripple confirming exact 1:1 hit point
    if (rippleTimer_ > 0.0f) {
        const auto uiNow = makeUiTokens(palNow);
        const float progress = 1.0f - (rippleTimer_ / 0.22f);
        const float r = 8.0f + progress * 20.0f;
        nvgBeginPath(vg);
        nvgCircle(vg, rippleX_, rippleY_, r);
        nvgStrokeColor(vg, uiNow.isDaylight
            ? nvgRGBAf(uiNow.accent.r, uiNow.accent.g, uiNow.accent.b, (1.0f - progress) * 0.55f)
            : nvgRGBA(255, 255, 255, static_cast<int>((1.0f - progress) * 140.0f)));
        nvgStrokeWidth(vg, 2.0f);
        nvgStroke(vg);
    }
}

void FoliaRootView::drawCoverArtCard(
    NVGcontext* vg,
    float x,
    float y,
    float size,
    float radius,
    const std::string& coverUrl,
    CollectionKind kind,
    const std::string& label,
    float alpha) {
    const int tex = app_.lookupOrRequestCover(coverUrl);
    nvgSave(vg);
    nvgGlobalAlpha(vg, std::clamp(alpha * homeLayerAlpha_, 0.0f, 1.0f));

    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, size, size, radius);
    if (tex > 0) {
        nvgFillPaint(vg, nvgImagePattern(vg, x, y, size, size, 0.0f, tex, 1.0f));
        nvgFill(vg);
    } else {
        // Curated Folia gradient placeholders per collection kind
        NVGcolor c1 = nvgRGBA(58, 72, 132, 235);
        NVGcolor c2 = nvgRGBA(26, 30, 56, 245);
        const char* glyph = "♪";
        if (kind == CollectionKind::Liked) {
            c1 = nvgRGBA(198, 56, 98, 242);
            c2 = nvgRGBA(68, 22, 52, 248);
            glyph = "♥";
        } else if (kind == CollectionKind::DailyRecommend) {
            c1 = nvgRGBA(212, 132, 58, 242);
            c2 = nvgRGBA(72, 36, 48, 248);
            glyph = "☀";
        } else if (kind == CollectionKind::Album) {
            c1 = nvgRGBA(66, 118, 168, 240);
            c2 = nvgRGBA(24, 38, 62, 248);
            glyph = "◎";
        } else if (kind == CollectionKind::Chart) {
            c1 = nvgRGBA(108, 74, 186, 240);
            c2 = nvgRGBA(30, 26, 68, 248);
            glyph = "★";
        } else if (kind == CollectionKind::LocalFolder) {
            c1 = nvgRGBA(44, 136, 128, 240);
            c2 = nvgRGBA(18, 42, 52, 248);
            glyph = "♫";
        }
        nvgFillPaint(vg, nvgLinearGradient(vg, x, y, x + size, y + size, c1, c2));
        nvgFill(vg);

        setSans(vg);
        nvgFontSize(vg, size * 0.28f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, nvgRGBA(255, 255, 255, 215));
        nvgText(vg, x + size * 0.5f, y + size * 0.44f, glyph, nullptr);

        if (size >= 110.0f && !label.empty()) {
            nvgFontSize(vg, std::clamp(size * 0.085f, 12.0f, 16.0f));
            nvgFillColor(vg, nvgRGBA(255, 255, 255, 195));
            nvgText(vg, x + size * 0.5f, y + size * 0.72f, truncateUtf8(label, 10).c_str(), nullptr);
        }
    }

    // Crisp Folia glass rim highlight
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, size, size, radius);
    nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 48));
    nvgStrokeWidth(vg, 1.25f);
    nvgStroke(vg);
    nvgRestore(vg);
}

void FoliaRootView::drawAccountAvatar(
    NVGcontext* vg,
    float cx,
    float cy,
    float radius,
    const AccountProfile& acc,
    bool isQq,
    bool showCornerBadge,
    NVGcolor ringColor) {
    const NVGcolor platformCol = isQq ? nvgRGB(34, 197, 94) : nvgRGB(230, 57, 70);
    const char* platformGlyph = isQq ? "Q" : "云";

    nvgSave(vg);
    if (acc.loggedIn) {
        const int tex = acc.avatarUrl.empty() ? 0 : app_.lookupOrRequestCover(acc.avatarUrl);
        if (tex > 0) {
            // Object-cover circular avatar rendering (matches folia-major AccountPicture)
            int iw = 0, ih = 0;
            nvgImageSize(vg, tex, &iw, &ih);
            const float d = radius * 2.0f;
            float drawW = d;
            float drawH = d;
            if (iw > 0 && ih > 0 && iw != ih) {
                const float aspect = static_cast<float>(iw) / static_cast<float>(ih);
                if (aspect > 1.0f) {
                    drawW = d * aspect;
                    drawH = d;
                } else {
                    drawW = d;
                    drawH = d / aspect;
                }
            }
            nvgBeginPath(vg);
            nvgCircle(vg, cx, cy, radius);
            nvgFillPaint(vg, nvgImagePattern(vg, cx - drawW * 0.5f, cy - drawH * 0.5f, drawW, drawH, 0.0f, tex, 1.0f));
            nvgFill(vg);
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 58));
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);
        } else {
            // Signed-in fallback while avatar is loading or absent: tinted circle with nickname initial
            nvgBeginPath(vg);
            nvgCircle(vg, cx, cy, radius);
            nvgFillColor(vg, nvgRGBA(44, 52, 74, 240));
            nvgFill(vg);
            nvgStrokeColor(vg, platformCol);
            nvgStrokeWidth(vg, 1.4f);
            nvgStroke(vg);

            std::string initial = firstUtf8Char(acc.nickname);
            if (initial.empty()) initial = platformGlyph;
            setSans(vg);
            nvgFontSize(vg, std::max(11.0f, radius * 0.88f));
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, nvgRGB(255, 255, 255));
            nvgText(vg, cx, cy, initial.c_str(), nullptr);
        }

        if (showCornerBadge) {
            const float badgeR = std::max(7.0f, radius * 0.44f);
            const float bx = cx + radius * 0.68f;
            const float by = cy + radius * 0.68f;
            nvgBeginPath(vg);
            nvgCircle(vg, bx, by, badgeR + 1.8f);
            nvgFillColor(vg, ringColor);
            nvgFill(vg);

            nvgBeginPath(vg);
            nvgCircle(vg, bx, by, badgeR);
            nvgFillColor(vg, platformCol);
            nvgFill(vg);

            setSans(vg);
            nvgFontSize(vg, std::max(8.5f, badgeR * 1.18f));
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, nvgRGB(255, 255, 255));
            nvgText(vg, bx, by, platformGlyph, nullptr);
        }
    } else {
        // Signed-out state: solid PlatformMark circle + amber indicator dot
        nvgBeginPath(vg);
        nvgCircle(vg, cx, cy, radius);
        nvgFillColor(vg, platformCol);
        nvgFill(vg);

        setSans(vg);
        nvgFontSize(vg, std::max(11.0f, radius * 0.80f));
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, nvgRGB(255, 255, 255));
        nvgText(vg, cx, cy, platformGlyph, nullptr);

        if (showCornerBadge) {
            const float dotR = std::max(4.0f, radius * 0.27f);
            const float bx = cx + radius * 0.70f;
            const float by = cy + radius * 0.70f;
            nvgBeginPath(vg);
            nvgCircle(vg, bx, by, dotR + 1.5f);
            nvgFillColor(vg, ringColor);
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgCircle(vg, bx, by, dotR);
            nvgFillColor(vg, nvgRGB(234, 179, 8));
            nvgFill(vg);
        }
    }
    nvgRestore(vg);
}

void FoliaRootView::drawHomeTopNav(NVGcontext* vg, float width, float dt) {
    const auto pal = app_.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const TopNavLayout layout(width);
    const float centerY = TopNavLayout::kTrayY + TopNavLayout::kTrayH * 0.5f;

    // 1. Left brand mark (clean minimalist typography aligned with header centerline)
    setSans(vg);
    nvgFontSize(vg, 22.0f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, 34.0f, centerY, "浮叶音乐", nullptr);

    // 2. Centered Primary Recessed Segmented Control (faithful to folia-major Grid3DHomeTabs.tsx!)
    // Flanking subtle Switch bumper hints [L] / [R] outside the pure segmented capsule
    drawKeycapBadge(vg, layout.trayX - 20.0f, centerY, 22.0f, 18.0f, "L", ui);
    drawKeycapBadge(vg, layout.trayX + layout.trayW + 20.0f, centerY, 22.0f, 18.0f, "R", ui);

    nvgBeginPath(vg);
    nvgRoundedRect(vg, layout.trayX, TopNavLayout::kTrayY, layout.trayW, TopNavLayout::kTrayH, TopNavLayout::kTrayH * 0.5f);
    nvgFillColor(vg, ui.navTrayBg);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.navTrayBorder);
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    static constexpr const char* kNavLabels[TopNavLayout::kTabCount] = {"网易云", "QQ音乐", "本地", "Navidrome", "设置"};
    const int activeIdx = activeTopTabIndex();
    const float targetX = layout.tabX[activeIdx];
    const float targetW = TopNavLayout::kTabWidths[activeIdx];
    if (!topPillInit_) {
        topPillX_ = targetX;
        topPillW_ = targetW;
        topPillInit_ = true;
    } else {
        const float k = 1.0f - std::exp(-std::clamp(dt, 0.001f, 0.05f) * 18.0f);
        topPillX_ += (targetX - topPillX_) * k;
        topPillW_ += (targetW - topPillW_) * k;
    }

    // Elevated pure white active tab pill with whisper-soft shadow (exact Grid3DHomeTabs bg-white shadow-sm)
    const float pillY = TopNavLayout::kTrayY + 3.0f;
    const float pillH = TopNavLayout::kTrayH - 6.0f;
    if (ui.isDaylight) {
        NVGpaint pSh = nvgBoxGradient(
            vg, topPillX_, pillY + 2.0f, topPillW_, pillH, pillH * 0.5f, 10.0f,
            nvgRGBA(15, 23, 42, 26), nvgRGBA(15, 23, 42, 0));
        nvgBeginPath(vg);
        nvgRect(vg, topPillX_ - 10.0f, pillY - 6.0f, topPillW_ + 20.0f, pillH + 18.0f);
        nvgFillPaint(vg, pSh);
        nvgFill(vg);
    }
    nvgBeginPath(vg);
    nvgRoundedRect(vg, topPillX_, pillY, topPillW_, pillH, pillH * 0.5f);
    nvgFillColor(vg, ui.navActiveBg);
    nvgFill(vg);

    const bool ncmLogged = app_.neteaseAccount().loggedIn;
    const bool qqLogged = app_.qqAccount().loggedIn;
    setSans(vg);
    for (int i = 0; i < TopNavLayout::kTabCount; ++i) {
        const bool active = (i == activeIdx);
        const float cx = layout.tabX[i] + TopNavLayout::kTabWidths[i] * 0.5f;
        const bool showDot = (i == 0 && ncmLogged) || (i == 1 && qqLogged);
        const float textX = showDot ? (cx + 5.0f) : cx;

        if (showDot) {
            const float dotX = layout.tabX[i] + (i == 0 ? 18.0f : 15.0f);
            nvgBeginPath(vg);
            nvgCircle(vg, dotX, centerY, 3.0f);
            nvgFillColor(vg, (i == 0) ? nvgRGB(230, 57, 70) : nvgRGB(22, 163, 74));
            nvgFill(vg);
        }

        nvgFontSize(vg, 13.8f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, active ? ui.navActiveText : ui.textSecondary);
        nvgText(vg, textX, centerY, kNavLabels[i], nullptr);
    }

    // 3. Right Search Recessed Pill (unified material with top segmented tray + vector magnifier + [X] keycap)
    nvgBeginPath(vg);
    nvgRoundedRect(vg, layout.searchX, TopNavLayout::kTrayY, layout.searchW, TopNavLayout::kTrayH, TopNavLayout::kTrayH * 0.5f);
    nvgFillColor(vg, ui.navTrayBg);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.navTrayBorder);
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    drawSearchIcon(vg, layout.searchX + 20.0f, centerY, 13.0f, ui.textMuted);
    setSans(vg);
    nvgFontSize(vg, 13.2f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, ui.textSecondary);
    nvgText(vg, layout.searchX + 35.0f, centerY, "搜索曲库...", nullptr);
    drawKeycapBadge(vg, layout.searchX + layout.searchW - 22.0f, centerY, 22.0f, 18.0f, "X", ui);
}

void FoliaRootView::drawOnlineSubTabs(NVGcontext* vg, float width, float dt) {
    const auto pal = app_.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const bool isOnline = (app_.homeGroup() == HomeGroup::Online);
    const SubTabLayout sub(width, isOnline);
    const float centerY = SubTabLayout::kBarY + SubTabLayout::kBarH * 0.5f;

    // Borderless lighter recessed sub-bar (exact folia-major GridViewTabs.tsx + pillChrome.ts tonal hierarchy:
    // deliberately uses subtle tonal highlight instead of a second bright white pill so Row 1 & Row 2 stay distinct!)
    nvgBeginPath(vg);
    nvgRoundedRect(vg, sub.barX, SubTabLayout::kBarY, sub.barW, SubTabLayout::kBarH, SubTabLayout::kBarH * 0.5f);
    nvgFillColor(vg, ui.subTrayBg);
    nvgFill(vg);

    const bool mapOn = app_.isGridMapOpen();
    const int activeSub = static_cast<int>(app_.onlineSubTab());

    // Smooth sliding secondary tonal pill across [GridMap] or [歌单 / 推荐 / 专辑]
    const float targetSubX = mapOn ? sub.gridX : (isOnline ? sub.subX[activeSub] : sub.gridX);
    const float targetSubW = mapOn ? SubTabLayout::kGridW : (isOnline ? SubTabLayout::kSubW : 0.0f);
    if (!subPillInit_ || (targetSubW > 0.0f && subPillW_ < 4.0f)) {
        subPillX_ = targetSubX;
        subPillW_ = targetSubW;
        subPillInit_ = true;
    } else {
        const float k = 1.0f - std::exp(-std::clamp(dt, 0.001f, 0.05f) * 18.0f);
        subPillX_ += (targetSubX - subPillX_) * k;
        subPillW_ += (targetSubW - subPillW_) * k;
    }

    if ((mapOn || isOnline) && subPillW_ > 4.0f) {
        const float hpY = SubTabLayout::kBarY + 3.0f;
        const float hpH = SubTabLayout::kBarH - 6.0f;
        nvgBeginPath(vg);
        nvgRoundedRect(vg, subPillX_, hpY, subPillW_, hpH, hpH * 0.5f);
        nvgFillColor(vg, ui.subActiveBg);
        nvgFill(vg);
    }

    // Left slot: GridMap overview toggle
    setSans(vg);
    const NVGcolor gridCol = mapOn ? ui.subActiveText : ui.textSecondary;
    nvgFontSize(vg, 12.4f);
    if (mapOn) {
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, gridCol);
        nvgText(vg, sub.gridX + SubTabLayout::kGridW * 0.5f, centerY, "返回轮播", nullptr);
    } else {
        drawGridIcon(vg, sub.gridX + 18.0f, centerY, 10.5f, gridCol);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, gridCol);
        nvgText(vg, sub.gridX + 29.0f, centerY, "全部总览", nullptr);
    }

    if (isOnline) {
        // Subtle 14px hairline divider matching GridViewTabs.tsx
        nvgBeginPath(vg);
        nvgMoveTo(vg, sub.divX, centerY - 7.0f);
        nvgLineTo(vg, sub.divX, centerY + 7.0f);
        nvgStrokeColor(vg, ui.divider);
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);

        static constexpr const char* kSubLabels[3] = {"歌单", "推荐", "专辑"};
        for (int i = 0; i < 3; ++i) {
            const bool sel = (!mapOn && activeSub == i);
            nvgFontSize(vg, 12.6f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, sel ? ui.subActiveText : ui.textSecondary);
            nvgText(vg, sub.subX[i] + SubTabLayout::kSubW * 0.5f, centerY, kSubLabels[i], nullptr);
        }

        // Whisper-subtle [ZL] hint neatly outside right edge of sub-bar
        drawKeycapBadge(vg, sub.barX + sub.barW + 20.0f, centerY, 26.0f, 17.0f, "ZL", ui);
    }

    // Quiet right-aligned status whisper aligned strictly with Search capsule's right edge
    const std::string status = app_.statusBannerSnapshot();
    if (!status.empty()) {
        setSans(vg);
        nvgFontSize(vg, 11.6f);
        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textMuted);
        nvgText(vg, width - 34.0f, centerY, truncateUtf8(status, 34).c_str(), nullptr);
    }
}

void FoliaRootView::drawCoverFlowCarousel(NVGcontext* vg, float width, float height, float dt) {
    const auto pal = app_.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto cards = app_.homeCardsSnapshot();
    const bool loading = app_.isLoadingHome();
    const float cx = width * 0.5f;
    const float cy = height * 0.455f;

    if (cards.empty()) {
        // Folia HomeNoticePanel style centered glass card
        const float nw = 520.0f;
        const float nh = 200.0f;
        const float nx = cx - nw * 0.5f;
        const float ny = cy - nh * 0.5f;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, nx, ny, nw, nh, 22.0f);
        nvgFillColor(vg, ui.panelBg);
        nvgFill(vg);
        nvgStrokeColor(vg, ui.borderStrong);
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);

        setSans(vg);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 20.0f);
        nvgFillColor(vg, ui.textPrimary);
        const char* headline = loading ? "正在同步曲库数据..."
            : (app_.homeGroup() == HomeGroup::Navidrome ? "尚未配置 Navidrome 自建曲库"
               : (app_.homeGroup() == HomeGroup::Local ? "本地曲库为空 (sdmc:/music)"
                  : (app_.activeOnlineAccount().loggedIn ? "当前分类暂无内容" : "登录账号同步你的喜欢、收藏与歌单")));
        nvgText(vg, cx, ny + 62.0f, headline, nullptr);

        nvgFontSize(vg, 13.5f);
        nvgFillColor(vg, ui.textSecondary);
        const std::string sub = app_.statusBannerSnapshot();
        nvgText(vg, cx, ny + 100.0f, sub.empty() ? "支持网易云音乐、QQ 音乐（QQ/微信扫码）与 Navidrome 直连" : sub.c_str(), nullptr);

        if (!loading) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, cx - 108.0f, ny + 132.0f, 216.0f, 40.0f, 20.0f);
            nvgFillColor(vg, ui.isDaylight ? ui.accent : toNvg(pal.accent, 0.85f));
            nvgFill(vg);
            nvgFontSize(vg, 14.0f);
            nvgFillColor(vg, ui.onAccent);
            const char* cta = (app_.homeGroup() == HomeGroup::Local) ? "重新扫描 SD 卡" : "前往账号与设置中心";
            nvgText(vg, cx, ny + 152.0f, cta, nullptr);
        }
        return;
    }

    const int n = static_cast<int>(cards.size());
    focusedCardIdx_ = std::clamp(focusedCardIdx_, 0, n - 1);
    carouselPos_ += (static_cast<float>(focusedCardIdx_) - carouselPos_) * std::min(1.0f, dt * 11.0f);
    if (std::abs(carouselPos_ - static_cast<float>(focusedCardIdx_)) < 0.004f) {
        carouselPos_ = static_cast<float>(focusedCardIdx_);
    }

    // Subtle horizontal horizon hairline behind cards (signature detail from img/1.png!)
    nvgBeginPath(vg);
    nvgMoveTo(vg, 90.0f, cy);
    nvgLineTo(vg, width - 90.0f, cy);
    nvgStrokeColor(vg, ui.divider);
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    // Draw cards back-to-front by distance from carouselPos_
    std::vector<int> drawOrder;
    const int centerInt = static_cast<int>(std::round(carouselPos_));
    for (int i = std::max(0, centerInt - 3); i <= std::min(n - 1, centerInt + 3); ++i) {
        drawOrder.push_back(i);
    }
    std::sort(drawOrder.begin(), drawOrder.end(), [&](int a, int b) {
        return std::abs(static_cast<float>(a) - carouselPos_) > std::abs(static_cast<float>(b) - carouselPos_);
    });

    const float baseSize = 276.0f;
    for (int idx : drawOrder) {
        const float rel = static_cast<float>(idx) - carouselPos_;
        const float absRel = std::abs(rel);
        if (absRel > 2.85f) continue;

        const float scale = 1.0f / (1.0f + absRel * 0.27f);
        const float cardSize = baseSize * scale;
        const float spacing = 272.0f * (1.0f - 0.08f * std::min(absRel, 2.0f));
        const float cardCx = cx + rel * spacing;
        const float cardX = cardCx - cardSize * 0.5f;
        const float cardY = cy - cardSize * 0.5f;
        const float alpha = std::clamp(1.0f - absRel * 0.28f, 0.20f, 1.0f);

        // Ambient glow / soft elevation shadow behind focused card
        if (absRel < 0.35f) {
            const float glowAlpha = (1.0f - absRel / 0.35f) * (ui.isDaylight ? 0.24f : 0.45f);
            NVGpaint shadow = nvgBoxGradient(
                vg, cardX - 8.0f, cardY + 12.0f, cardSize + 16.0f, cardSize + 16.0f,
                26.0f, 44.0f, ui.isDaylight ? nvgRGBA(15, 23, 42, static_cast<int>(glowAlpha * 255.0f)) : toNvg(pal.accent, glowAlpha),
                nvgRGBA(0, 0, 0, 0));
            nvgBeginPath(vg);
            nvgRect(vg, cardX - 54.0f, cardY - 40.0f, cardSize + 108.0f, cardSize + 108.0f);
            nvgFillPaint(vg, shadow);
            nvgFill(vg);
        }

        drawCoverArtCard(vg, cardX, cardY, cardSize, 20.0f * scale,
                         cards[idx].coverUrl, cards[idx].kind, cards[idx].name, alpha);

        // Depth scrim over unfocused side cards (frosted light veil in Daylight, dark scrim in Night)
        if (absRel > 0.08f) {
            const float scrimA = ui.isDaylight
                ? std::min(0.42f, absRel * 0.18f)
                : std::min(0.55f, absRel * 0.24f);
            nvgBeginPath(vg);
            nvgRoundedRect(vg, cardX, cardY, cardSize, cardSize, 20.0f * scale);
            nvgFillColor(vg, nvgRGBAf(ui.scrimColor.r, ui.scrimColor.g, ui.scrimColor.b, scrimA));
            nvgFill(vg);
        }

        // Category pill on top-left corner of center card
        if (absRel < 0.35f) {
            const char* kindTxt = collectionKindLabel(cards[idx].kind);
            nvgBeginPath(vg);
            nvgRoundedRect(vg, cardX + 12.0f, cardY + 12.0f, 76.0f, 24.0f, 12.0f);
            nvgFillColor(vg, cards[idx].isLiked ? nvgRGBA(218, 56, 98, 224) : nvgRGBA(18, 22, 34, 198));
            nvgFill(vg);
            setSans(vg);
            nvgFontSize(vg, 11.5f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, nvgRGB(255, 255, 255));
            nvgText(vg, cardX + 50.0f, cardY + 24.0f, kindTxt, nullptr);
        }
    }

    // Left / right soft vector chevron hints for touch convenience
    const NVGcolor chevCol = ui.isDaylight ? nvgRGBA(22, 28, 42, 130) : nvgRGBA(255, 255, 255, 130);
    if (focusedCardIdx_ > 0) {
        drawChevronIcon(vg, 44.0f, cy, 18.0f, false, chevCol, 2.4f);
    }
    if (focusedCardIdx_ < n - 1) {
        drawChevronIcon(vg, width - 44.0f, cy, 18.0f, true, chevCol, 2.4f);
    }
    setSans(vg);

    // Centered large title & metadata directly below center card (signature img/1.png layout!)
    const auto& cur = cards[focusedCardIdx_];
    const float titleY = cy + baseSize * 0.5f + 36.0f;
    nvgFontSize(vg, 26.0f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, cx, titleY, truncateUtf8(cur.name, 26).c_str(), nullptr);

    std::string meta = std::string(collectionKindLabel(cur.kind));
    if (cur.trackCount > 0) meta += "  ·  " + std::to_string(cur.trackCount) + " 首";
    if (!cur.creator.empty()) meta += "  ·  " + truncateUtf8(cur.creator, 16);
    meta += "  ·  " + std::to_string(focusedCardIdx_ + 1) + "/" + std::to_string(n);

    nvgFontSize(vg, 13.5f);
    nvgFillColor(vg, ui.textSecondary);
    nvgText(vg, cx, titleY + 32.0f, meta.c_str(), nullptr);

    nvgFontSize(vg, 12.0f);
    nvgFillColor(vg, ui.accent);
    nvgText(vg, cx, titleY + 56.0f, "点击封面或 [A] 打开  ·  [L/R] 切换平台/曲库  ·  [↑] 总览  ·  [↓] 账号切换", nullptr);
}

void FoliaRootView::drawGridMapOverview(NVGcontext* vg, float width, float height) {
    const auto pal = app_.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto cards = app_.homeCardsSnapshot();
    const int n = static_cast<int>(cards.size());

    const float padX = 44.0f;
    const float startY = 114.0f;
    const float availW = width - padX * 2.0f;
    const float gap = 20.0f;
    const float cellW = (availW - gap * 3.0f) / 4.0f;
    const float cellH = 236.0f;
    const int maxScrollRow = std::max(0, (n + 3) / 4 - 2);
    gridMapScrollRow_ = std::clamp(gridMapScrollRow_, 0, maxScrollRow);

    if (cards.empty()) {
        setSans(vg);
        nvgFontSize(vg, 16.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, width * 0.5f, height * 0.5f, "当前分类暂无歌单或专辑", nullptr);
        return;
    }

    for (int r = 0; r < 2; ++r) {
        for (int c = 0; c < 4; ++c) {
            int idx = (gridMapScrollRow_ + r) * 4 + c;
            if (idx >= n) break;

            float cx = padX + static_cast<float>(c) * (cellW + gap);
            float cy = startY + static_cast<float>(r) * (cellH + 16.0f);
            bool sel = (idx == focusedCardIdx_);

            nvgBeginPath(vg);
            nvgRoundedRect(vg, cx, cy, cellW, cellH, 16.0f);
            nvgFillColor(vg, sel ? (ui.isDaylight ? ui.panelBgStrong : toNvg(pal.accent, 0.24f)) : ui.panelBg);
            nvgFill(vg);
            nvgStrokeColor(vg, sel ? ui.accent : ui.border);
            nvgStrokeWidth(vg, sel ? 1.8f : 1.0f);
            nvgStroke(vg);

            const float coverSize = 152.0f;
            const float coverX = cx + (cellW - coverSize) * 0.5f;
            drawCoverArtCard(vg, coverX, cy + 12.0f, coverSize, 13.0f,
                             cards[idx].coverUrl, cards[idx].kind, cards[idx].name, 1.0f);

            setSans(vg);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
            nvgFontSize(vg, 14.0f);
            nvgFillColor(vg, ui.textPrimary);
            nvgText(vg, cx + cellW * 0.5f, cy + 174.0f, truncateUtf8(cards[idx].name, 14).c_str(), nullptr);

            std::string sub = std::string(collectionKindLabel(cards[idx].kind));
            if (cards[idx].trackCount > 0) sub += " · " + std::to_string(cards[idx].trackCount) + " 首";
            nvgFontSize(vg, 11.8f);
            nvgFillColor(vg, ui.textSecondary);
            nvgText(vg, cx + cellW * 0.5f, cy + 198.0f, sub.c_str(), nullptr);
        }
    }
}

void FoliaRootView::drawCollectionDetailView(NVGcontext* vg, float width, float height) {
    const auto pal = app_.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto colOpt = app_.openedCollectionSnapshot();
    const auto tracks = app_.detailTracksSnapshot();
    const bool loading = app_.isLoadingDetail();
    const auto playing = app_.currentTrack();
    const std::string status = app_.statusBannerSnapshot();

    const float leftX = 32.0f;
    const float topY = 74.0f;
    const float leftW = 320.0f;
    const float contentH = height - 168.0f;

    // Left Hero Info Card (matches Folia GridView side panel)
    if (ui.isDaylight) {
        NVGpaint lSh = nvgBoxGradient(vg, leftX, topY + 6.0f, leftW, contentH, 20.0f, 22.0f,
                                      nvgRGBA(15, 23, 42, 24), nvgRGBA(15, 23, 42, 0));
        nvgBeginPath(vg);
        nvgRect(vg, leftX - 22.0f, topY - 14.0f, leftW + 44.0f, contentH + 38.0f);
        nvgFillPaint(vg, lSh);
        nvgFill(vg);
    }
    nvgBeginPath(vg);
    nvgRoundedRect(vg, leftX, topY, leftW, contentH, 20.0f);
    nvgFillColor(vg, ui.panelBg);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.border);
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    // Back button pill inside left top (vector arrow + label)
    nvgBeginPath(vg);
    nvgRoundedRect(vg, leftX + 14.0f, topY + 14.0f, 108.0f, 34.0f, 17.0f);
    nvgFillColor(vg, ui.itemAltBg);
    nvgFill(vg);
    drawBackArrowIcon(vg, leftX + 34.0f, topY + 31.0f, 12.0f, ui.textPrimary);
    setSans(vg);
    nvgFontSize(vg, 13.5f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, leftX + 47.0f, topY + 31.0f, "返回 [B]", nullptr);

    // Collection cover artwork (208x208 centered)
    const float coverSize = 208.0f;
    const float coverX = leftX + (leftW - coverSize) * 0.5f;
    const float coverY = topY + 62.0f;
    const std::string colName = colOpt ? colOpt->name : app_.detailTitleSnapshot();
    const std::string colCover = colOpt ? colOpt->coverUrl : std::string();
    const CollectionKind colKind = colOpt ? colOpt->kind : CollectionKind::Playlist;
    drawCoverArtCard(vg, coverX, coverY, coverSize, 16.0f, colCover, colKind, colName, 1.0f);

    // Title & creator metadata
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
    nvgFontSize(vg, 18.5f);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, leftX + leftW * 0.5f, coverY + coverSize + 18.0f, truncateUtf8(colName, 16).c_str(), nullptr);

    std::string meta = std::string(collectionKindLabel(colKind)) + " · " + std::to_string(tracks.size()) + " 首";
    if (colOpt && !colOpt->creator.empty()) {
        meta += " · " + truncateUtf8(colOpt->creator, 10);
    }
    nvgFontSize(vg, 12.5f);
    nvgFillColor(vg, ui.textSecondary);
    nvgText(vg, leftX + leftW * 0.5f, coverY + coverSize + 46.0f, meta.c_str(), nullptr);

    // Play All & Shuffle pills (matches GridView Play All / Shuffle split bar)
    const float actY = topY + contentH - 64.0f;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, leftX + 16.0f, actY, 168.0f, 44.0f, 22.0f);
    nvgFillColor(vg, ui.isDaylight ? ui.accent : toNvg(pal.accent, 0.88f));
    nvgFill(vg);
    drawPlayIcon(vg, leftX + 64.0f, actY + 22.0f, 12.0f, ui.onAccent);
    nvgFontSize(vg, 14.5f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, ui.onAccent);
    nvgText(vg, leftX + 78.0f, actY + 22.0f, "播放全部", nullptr);

    nvgBeginPath(vg);
    nvgRoundedRect(vg, leftX + 194.0f, actY, 110.0f, 44.0f, 22.0f);
    nvgFillColor(vg, ui.itemAltBg);
    nvgFill(vg);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, leftX + 249.0f, actY + 22.0f, "随机播放", nullptr);

    // Right Track List Surface
    const float rightX = leftX + leftW + 20.0f;
    const float rightW = width - rightX - 32.0f;

    if (ui.isDaylight) {
        NVGpaint rSh = nvgBoxGradient(vg, rightX, topY + 6.0f, rightW, contentH, 20.0f, 22.0f,
                                      nvgRGBA(15, 23, 42, 24), nvgRGBA(15, 23, 42, 0));
        nvgBeginPath(vg);
        nvgRect(vg, rightX - 22.0f, topY - 14.0f, rightW + 44.0f, contentH + 38.0f);
        nvgFillPaint(vg, rSh);
        nvgFill(vg);
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, rightX, topY, rightW, contentH, 20.0f);
    nvgFillColor(vg, ui.panelBg);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.border);
    nvgStroke(vg);

    nvgFontSize(vg, 16.0f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, rightX + 20.0f, topY + 16.0f, "曲目列表", nullptr);

    if (!status.empty()) {
        nvgFontSize(vg, 12.8f);
        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_TOP);
        nvgFillColor(vg, ui.accent);
        nvgText(vg, rightX + rightW - 20.0f, topY + 18.0f, truncateUtf8(status, 36).c_str(), nullptr);
    }

    if (tracks.empty()) {
        nvgFontSize(vg, 15.0f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, rightX + rightW * 0.5f, topY + contentH * 0.5f,
                loading ? "正在加载歌单曲目..." : "暂无曲目（可尝试返回后刷新或重新扫码登录）", nullptr);
        return;
    }

    const float rowH = 54.0f;
    const float rowStride = 58.0f;
    const int maxTr = std::max(1, static_cast<int>((contentH - 60.0f) / rowStride));
    selectedDetailTrackIdx_ = std::clamp(selectedDetailTrackIdx_, 0, static_cast<int>(tracks.size()) - 1);
    const int trStart = std::max(0, selectedDetailTrackIdx_ - maxTr / 2);

    for (int i = trStart; i < static_cast<int>(tracks.size()) && (i - trStart) < maxTr; ++i) {
        float ry = topY + 50.0f + static_cast<float>(i - trStart) * rowStride;
        bool sel = (i == selectedDetailTrackIdx_);
        bool isPlaying = playing && (playing->id == tracks[i].id && playing->source == tracks[i].source);

        nvgBeginPath(vg);
        nvgRoundedRect(vg, rightX + 12.0f, ry, rightW - 24.0f, rowH, 12.0f);
        nvgFillColor(vg, sel ? ui.itemActiveBg : (isPlaying ? ui.itemAltBg : ui.itemBg));
        nvgFill(vg);
        if (sel && ui.isDaylight) {
            nvgStrokeColor(vg, nvgRGBAf(ui.accent.r, ui.accent.g, ui.accent.b, 0.55f));
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);
        }

        // Track index or vector playing indicator
        if (isPlaying) {
            drawPlayIcon(vg, rightX + 34.0f, ry + rowH * 0.5f, 11.0f, ui.accent);
        } else {
            char idxBuf[12];
            std::snprintf(idxBuf, sizeof(idxBuf), "%02d", i + 1);
            nvgFontSize(vg, 12.5f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, ui.textMuted);
            nvgText(vg, rightX + 34.0f, ry + rowH * 0.5f, idxBuf, nullptr);
        }

        // Mini 40x40 rounded song cover art
        drawCoverArtCard(vg, rightX + 54.0f, ry + 7.0f, 40.0f, 8.0f,
                         tracks[i].coverUrl, CollectionKind::Album, "", 1.0f);

        // Title + VIP badge
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFontSize(vg, 15.0f);
        nvgFillColor(vg, isPlaying ? ui.accent : ui.textPrimary);
        std::string titleText = truncateUtf8(tracks[i].title, 34);
        if (tracks[i].isVip) titleText += "  [VIP]";
        nvgText(vg, rightX + 106.0f, ry + 8.0f, titleText.c_str(), nullptr);

        nvgFontSize(vg, 12.2f);
        nvgFillColor(vg, ui.textSecondary);
        std::string sub = tracks[i].artist + (tracks[i].album.empty() ? "" : ("  ·  " + tracks[i].album));
        nvgText(vg, rightX + 106.0f, ry + 30.0f, truncateUtf8(sub, 44).c_str(), nullptr);

        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 12.8f);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, rightX + rightW - 26.0f, ry + rowH * 0.5f, fmtDuration(tracks[i].durationSec).c_str(), nullptr);
    }
}

void FoliaRootView::syncNavDraftIfNeeded() {
    if (!navDraftLoaded_) {
        auto cfg = app_.navidromeConfig();
        if (!cfg.serverUrl.empty() || !cfg.username.empty() || !cfg.password.empty()) {
            navDraft_ = cfg;
            navDraftLoaded_ = true;
        }
    }
}

int FoliaRootView::settingsActionCount(int category) const {
    if (category == 0) return 4;
    if (category == 1) return 4;
    if (category == 2) return 5;
    return 10;
}

void FoliaRootView::activateSettingsAction(int category, int actionIdx) {
    syncNavDraftIfNeeded();
    if (category == 0) {
        if (actionIdx == 0) {
            app_.playUiSound(UiSound::Click);
            app_.startNeteaseQrLoginAsync();
        } else if (actionIdx == 1) {
            app_.playUiSound(UiSound::Click);
            brls::Application::getImeManager()->openForText([this](std::string text) {
                if (!text.empty()) {
                    if (text.find('=') == std::string::npos) text = "MUSIC_U=" + text;
                    app_.setNeteaseCookieAsync(text);
                }
            }, "网易云 Cookie 登录", "输入 MUSIC_U=... 或完整 Cookie", 512, "");
        } else if (actionIdx == 2) {
            auto qr = app_.qrSessionSnapshot();
            if (qr.provider == QrLoginProvider::Netease &&
                (qr.status == QrLoginStatus::WaitingScan || qr.status == QrLoginStatus::WaitingConfirm)) {
                app_.playUiSound(UiSound::Back);
                app_.cancelQrLogin();
            } else {
                app_.playUiSound(UiSound::TabSwitch);
                app_.setActiveOnlineSource(SourceId::Netease);
                app_.setHomeGroup(HomeGroup::Online);
                app_.setOnlineSubTab(OnlineSubTab::Playlists);
            }
        } else if (actionIdx == 3) {
            app_.playUiSound(UiSound::Back);
            app_.logoutNetease();
        }
        return;
    }

    if (category == 1) {
        if (actionIdx == 0) {
            app_.playUiSound(UiSound::Click);
            app_.startQqQrLoginAsync();
        } else if (actionIdx == 1) {
            app_.playUiSound(UiSound::Click);
            app_.startWechatQrLoginAsync();
        } else if (actionIdx == 2) {
            app_.playUiSound(UiSound::Click);
            brls::Application::getImeManager()->openForText([this](std::string text) {
                if (!text.empty()) {
                    app_.setQqCookieAsync(text);
                }
            }, "QQ 音乐 Cookie 登录", "输入包含 uin=...; qm_keyst=... 的 Cookie", 512, "");
        } else if (actionIdx == 3) {
            auto qr = app_.qrSessionSnapshot();
            app_.playUiSound(UiSound::Back);
            if ((qr.provider == QrLoginProvider::QqMobile || qr.provider == QrLoginProvider::QqWechat) &&
                (qr.status == QrLoginStatus::WaitingScan || qr.status == QrLoginStatus::WaitingConfirm)) {
                app_.cancelQrLogin();
            } else {
                app_.logoutQq();
            }
        }
        return;
    }

    if (category == 2) {
        if (actionIdx == 0) {
            app_.playUiSound(UiSound::Click);
            brls::Application::getImeManager()->openForText([this](std::string text) {
                navDraft_.serverUrl = text;
                navDraftLoaded_ = true;
            }, "Navidrome 服务器地址", "例如 https://music.example.com", 256, navDraft_.serverUrl);
        } else if (actionIdx == 1) {
            app_.playUiSound(UiSound::Click);
            brls::Application::getImeManager()->openForText([this](std::string text) {
                navDraft_.username = text;
                navDraftLoaded_ = true;
            }, "Navidrome 用户名", "输入 Subsonic / Navidrome 用户名", 128, navDraft_.username);
        } else if (actionIdx == 2) {
            app_.playUiSound(UiSound::Click);
            brls::Application::getImeManager()->openForText([this](std::string text) {
                navDraft_.password = text;
                navDraftLoaded_ = true;
            }, "Navidrome 密码", "输入登录密码（本地加密保存）", 128, navDraft_.password);
        } else if (actionIdx == 3) {
            app_.playUiSound(UiSound::Click);
            app_.configureNavidrome(navDraft_);
        } else if (actionIdx == 4) {
            app_.playUiSound(UiSound::Back);
            navDraft_ = NavidromeConfig{};
            navDraftLoaded_ = true;
            app_.logoutNavidrome();
        }
        return;
    }

    if (actionIdx == 0) { app_.cycleAudioQuality(); app_.playUiSound(UiSound::Click); }
    else if (actionIdx == 1) { app_.cycleVisualizerStyle(1); app_.playUiSound(UiSound::SliderTick); }
    else if (actionIdx == 2) { app_.cycleBackgroundStyle(); app_.playUiSound(UiSound::SliderTick); }
    else if (actionIdx == 3) {
        if (app_.backgroundStyle() == BackgroundStyle::Custom) {
            app_.playUiSound(UiSound::Click);
            brls::Application::getImeManager()->openForText([this](std::string text) {
                app_.setCustomBackgroundSource(text);
            }, "自定义背景壁纸路径或图片链接", "留空自动载入 sdmc:/switch/FoliaNX/background.jpg", 256, app_.customBackgroundSource());
        } else {
            app_.cycleNomandEffect();
            app_.playUiSound(UiSound::SliderTick);
        }
    }
    else if (actionIdx == 4) { app_.toggleDaylightMode(); app_.playUiSound(UiSound::Click); }
    else if (actionIdx == 5) { app_.toggleUiSound(); }
    else if (actionIdx == 6) {
        if (app_.reconnectBgSysmodule()) {
            app_.playUiSound(UiSound::Click);
        } else {
            app_.playUiSound(UiSound::FocusError);
        }
    }
    else if (actionIdx == 7) { app_.cycleCacheLimitMb(); app_.playUiSound(UiSound::SliderTick); }
    else if (actionIdx == 8) { app_.clearAudioCache(); app_.playUiSound(UiSound::Back); }
    else if (actionIdx == 9) { app_.playUiSound(UiSound::Click); app_.rescanLocalLibraryAsync(); }
}

void FoliaRootView::drawSettingsSurface(NVGcontext* vg, float width, float height) {
    syncNavDraftIfNeeded();
    const auto pal = app_.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto ncm = app_.neteaseAccount();
    const auto qq = app_.qqAccount();
    const auto nav = app_.navidromeAccount();
    const auto qr = app_.qrSessionSnapshot();
    const std::string status = app_.statusBannerSnapshot();

    const float leftX = 32.0f;
    const float topY = 76.0f;
    const float leftW = 304.0f;
    const float contentH = height - 170.0f;

    if (ui.isDaylight) {
        NVGpaint slSh = nvgBoxGradient(vg, leftX, topY + 6.0f, leftW, contentH, 18.0f, 22.0f,
                                       nvgRGBA(15, 23, 42, 24), nvgRGBA(15, 23, 42, 0));
        nvgBeginPath(vg);
        nvgRect(vg, leftX - 22.0f, topY - 14.0f, leftW + 44.0f, contentH + 38.0f);
        nvgFillPaint(vg, slSh);
        nvgFill(vg);
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, leftX, topY, leftW, contentH, 18.0f);
    nvgFillColor(vg, ui.panelBg);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.border);
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    setSans(vg);
    nvgFontSize(vg, 15.0f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    nvgFillColor(vg, ui.textSecondary);
    nvgText(vg, leftX + 18.0f, topY + 14.0f, "账号与系统设置", nullptr);

    struct CatItem { std::string title; std::string sub; bool online = false; bool expired = false; };
    std::vector<CatItem> cats = {
        {"网易云音乐", ncm.authExpired ? "登录已过期 · 请重新扫码" : (ncm.loggedIn ? ("已登录 · " + ncm.nickname) : "未登录 · 点击扫码"), ncm.loggedIn, ncm.authExpired},
        {"QQ 音乐", qq.authExpired ? "登录已过期 · 请重新扫码" : (qq.loggedIn ? ("已登录 · " + qq.nickname) : "未登录 · QQ/微信扫码"), qq.loggedIn, qq.authExpired},
        {"Navidrome 自建库", nav.loggedIn ? ("已连接 · " + nav.nickname) : "OpenSubsonic 直连配置", nav.loggedIn, false},
        {"播放与显示偏好", std::string(audioQualityLabel(app_.preferredQuality())) + " · " + visualizerStyleName(app_.visualizerStyle()), false, false},
    };

    const float catH = 68.0f;
    const float catStride = 76.0f;
    for (int i = 0; i < static_cast<int>(cats.size()); ++i) {
        float ry = topY + 48.0f + static_cast<float>(i) * catStride;
        bool activeCat = (i == settingsCategoryIdx_);
        bool focused = activeCat && focusOnSettingsNav_;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, leftX + 10.0f, ry, leftW - 20.0f, catH, 13.0f);
        nvgFillColor(vg, focused
            ? (ui.isDaylight ? nvgRGBAf(ui.accent.r, ui.accent.g, ui.accent.b, 0.22f) : toNvg(pal.accent, 0.44f))
            : (activeCat ? ui.itemActiveBg : ui.itemBg));
        nvgFill(vg);
        if (activeCat) {
            nvgStrokeColor(vg, ui.accent);
            nvgStrokeWidth(vg, 1.3f);
            nvgStroke(vg);
        }

        nvgBeginPath(vg);
        nvgCircle(vg, leftX + 26.0f, ry + 22.0f, 4.5f);
        nvgFillColor(vg, cats[i].expired
            ? nvgRGB(239, 68, 68)
            : (cats[i].online
                ? (ui.isDaylight ? nvgRGB(22, 163, 74) : nvgRGB(82, 214, 138))
                : (ui.isDaylight ? nvgRGBA(15, 23, 42, 65) : nvgRGBA(255, 255, 255, 65))));
        nvgFill(vg);

        nvgFontSize(vg, 15.5f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, leftX + 38.0f, ry + 13.0f, cats[i].title.c_str(), nullptr);

        nvgFontSize(vg, 12.0f);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, leftX + 22.0f, ry + 40.0f, truncateUtf8(cats[i].sub, 20).c_str(), nullptr);
    }

    const float rightX = leftX + leftW + 20.0f;
    const float rightW = width - rightX - 32.0f;
    if (ui.isDaylight) {
        NVGpaint srSh = nvgBoxGradient(vg, rightX, topY + 6.0f, rightW, contentH, 18.0f, 22.0f,
                                       nvgRGBA(15, 23, 42, 24), nvgRGBA(15, 23, 42, 0));
        nvgBeginPath(vg);
        nvgRect(vg, rightX - 22.0f, topY - 14.0f, rightW + 44.0f, contentH + 38.0f);
        nvgFillPaint(vg, srSh);
        nvgFill(vg);
    }
    nvgBeginPath(vg);
    nvgRoundedRect(vg, rightX, topY, rightW, contentH, 18.0f);
    nvgFillColor(vg, ui.panelBg);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.border);
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    static constexpr const char* kCatTitles[4] = {
        "网易云音乐 · Switch 原生直连账号",
        "QQ 音乐 · Switch 原生直连账号",
        "Navidrome / OpenSubsonic 自建曲库",
        "播放音质与 Folia 视觉偏好",
    };
    nvgFontSize(vg, 18.0f);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, rightX + 20.0f, topY + 14.0f, kCatTitles[settingsCategoryIdx_], nullptr);

    if (!status.empty()) {
        nvgFontSize(vg, 13.0f);
        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_TOP);
        nvgFillColor(vg, ui.accent);
        nvgText(vg, rightX + rightW - 20.0f, topY + 18.0f, truncateUtf8(status, 34).c_str(), nullptr);
    }

    const bool hasSummaryCard = (settingsCategoryIdx_ != 3);
    if (hasSummaryCard) {
        std::string sumMain;
        std::string sumSub;
        bool sumOnline = false;
        bool sumExpired = false;
        if (settingsCategoryIdx_ == 0) {
            sumOnline = ncm.loggedIn;
            sumExpired = ncm.authExpired;
            sumMain = ncm.authExpired
                ? ("授权已过期：" + ncm.nickname + "  (请重新扫码恢复 VIP)")
                : (ncm.loggedIn ? ("当前登录：" + ncm.nickname + "  (" + ncm.statusText + ")") : "当前状态：未登录网易云音乐");
            sumSub = ncm.authExpired
                ? "网易云 Cookie 已失效，当前 VIP 歌曲将仅能试听，请点击下方重新扫码登录"
                : (ncm.loggedIn ? ("UID: " + ncm.userId + " · 已同步我喜欢、自建/收藏歌单、收藏专辑与日推")
                                : "支持手机网易云扫码或粘贴 MUSIC_U，登录后自动加载个人曲库");
        } else if (settingsCategoryIdx_ == 1) {
            sumOnline = qq.loggedIn;
            sumExpired = qq.authExpired;
            sumMain = qq.authExpired
                ? ("授权已过期：" + qq.nickname + "  (请重新扫码恢复绿钻)")
                : (qq.loggedIn ? ("当前登录：" + qq.nickname + "  (" + qq.statusText + ")") : "当前状态：未登录 QQ 音乐");
            sumSub = qq.authExpired
                ? "QQ 音乐登录凭据已过期（静默续期未生效），VIP 歌曲将回退 60 秒试听，请重新扫码（建议微信扫码支持自动续期）"
                : (qq.loggedIn ? ("账号 ID: " + qq.userId + " · 已启用 QIMEI + encryptUin，支持自动续期与完整曲库")
                               : "推荐使用微信扫码（支持自动续期）或手机 QQ 扫码登录");
        } else {
            sumOnline = nav.loggedIn;
            sumMain = nav.loggedIn ? ("已连接 Navidrome · 用户 " + nav.nickname) : "尚未连接到 Navidrome / Subsonic 服务器";
            sumSub = nav.loggedIn ? nav.statusText : "填写服务器地址、用户名与密码后点击「测试连接并加密保存」即可直连";
        }

        nvgBeginPath(vg);
        nvgRoundedRect(vg, rightX + 18.0f, topY + 48.0f, rightW - 36.0f, 64.0f, 13.0f);
        nvgFillColor(vg, sumExpired ? nvgRGBA(239, 68, 68, ui.isDaylight ? 28 : 42) : (sumOnline ? ui.itemActiveBg : ui.itemBg));
        nvgFill(vg);
        nvgStrokeColor(vg, sumExpired ? nvgRGB(239, 68, 68) : (sumOnline ? ui.accent : ui.border));
        nvgStroke(vg);

        float sumTextX = rightX + 34.0f;
        if (settingsCategoryIdx_ == 0 || settingsCategoryIdx_ == 1) {
            const bool isQqCat = (settingsCategoryIdx_ == 1);
            drawAccountAvatar(vg, rightX + 52.0f, topY + 80.0f, 22.0f, isQqCat ? qq : ncm, isQqCat, true, ui.avatarRing);
            sumTextX = rightX + 88.0f;
        }

        setSans(vg);
        nvgFontSize(vg, 15.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, sumTextX, topY + 59.0f, sumMain.c_str(), nullptr);
        nvgFontSize(vg, 12.2f);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, sumTextX, topY + 84.0f, sumSub.c_str(), nullptr);
    }

    const bool qrMatchesCat = (app_.qrTextureHandle() > 0) &&
        (qr.status == QrLoginStatus::WaitingScan || qr.status == QrLoginStatus::WaitingConfirm) &&
        ((settingsCategoryIdx_ == 0 && qr.provider == QrLoginProvider::Netease) ||
         (settingsCategoryIdx_ == 1 && (qr.provider == QrLoginProvider::QqMobile || qr.provider == QrLoginProvider::QqWechat)));

    struct ActionRow { std::string label; std::string value; bool emphasize = false; };
    std::vector<ActionRow> actions;
    if (settingsCategoryIdx_ == 0) {
        actions = {
            {"手机网易云 App 扫码登录", qrMatchesCat ? "刷新二维码" : "生成二维码", true},
            {"手动粘贴 Cookie 登录", "输入 MUSIC_U", false},
            {qrMatchesCat ? "取消当前扫码" : "切回网易云歌单首页", qrMatchesCat ? "取消" : "查看歌单", false},
            {"退出网易云账号", ncm.loggedIn ? "清除本地凭据" : "当前未登录", false},
        };
    } else if (settingsCategoryIdx_ == 1) {
        actions = {
            {"手机 QQ 扫码登录", "QQ 互联官方扫码", true},
            {"手机微信扫码登录", "微信官方扫码", true},
            {"手动粘贴 Cookie 登录", "uin + qm_keyst", false},
            {qrMatchesCat ? "取消当前扫码" : "退出 QQ 音乐账号", qrMatchesCat ? "取消" : (qq.loggedIn ? "清除凭据" : "当前未登录"), false},
        };
    } else if (settingsCategoryIdx_ == 2) {
        actions = {
            {"服务器地址 (URL)", navDraft_.serverUrl.empty() ? "点击输入，如 https://music.example.com" : navDraft_.serverUrl, false},
            {"用户名", navDraft_.username.empty() ? "点击输入用户名" : navDraft_.username, false},
            {"密码", navDraft_.password.empty() ? "点击输入密码" : "•••••••• (已填写)", false},
            {"测试连接并加密保存", "Ping 验证", true},
            {"断开并清除 Navidrome 配置", nav.loggedIn ? "清除配置" : "重置表单", false},
        };
    } else {
        const std::string bgRowVal = app_.isBgSysmoduleConnected()
            ? "已连接 · 四源后台续播就绪"
            : "未启用 (按 A 重试连接)";
        const std::uint32_t cLimit = app_.cacheLimitMb();
        const std::uint32_t cUsed = app_.cacheUsedMb();
        const std::uint32_t cCount = app_.cacheTrackCount();
        std::string cacheLimitVal;
        if (cLimit == 0) {
            cacheLimitVal = "已关闭 · 不占用空间";
        } else {
            cacheLimitVal = AudioCacheManager::formatLimitLabel(cLimit) +
                " · 已用 " + std::to_string(cUsed) + " MB (" + std::to_string(cCount) + " 首)";
        }
        const std::string clearCacheVal = (cCount > 0 || cUsed > 0)
            ? ("点击释放 " + std::to_string(cUsed) + " MB (" + std::to_string(cCount) + " 首)")
            : "当前无缓存文件";
        const bool isCustomBg = (app_.backgroundStyle() == BackgroundStyle::Custom);
        actions = {
            {"偏好在线音质", audioQualityLabel(app_.preferredQuality()), false},
            {"歌词舞台主题风格", visualizerStyleName(app_.visualizerStyle()), false},
            {"动态背景着色器引擎", backgroundStyleName(app_.backgroundStyle()), false},
            {isCustomBg ? "自定义壁纸路径 / 链接" : "漫游纸面滤镜 (Nomand)",
             isCustomBg ? app_.customBackgroundLabel() : nomandEffectName(app_.nomandEffect()), false},
            {"日间 / 夜间配色模式", app_.isDaylightMode() ? "日间柔光" : "深邃暗夜", false},
            {"按键交互音效", app_.isUiSoundEnabled() ? "开启 (Switch 风格)" : "关闭", false},
            {"后台播放模块 (folia-sys)", bgRowVal, false},
            {"音频缓存上限 (自动淘汰最少播放)", cacheLimitVal, false},
            {"清空本地音频缓存", clearCacheVal, false},
            {"重新扫描本地 SD 卡曲库", "sdmc:/music", true},
        };
    }

    const float btnX = rightX + 18.0f;
    const float btnW = qrMatchesCat ? (rightW - 300.0f) : (rightW - 36.0f);
    const float btnStartY = hasSummaryCard ? (topY + 128.0f) : (topY + 46.0f);
    const float btnH = hasSummaryCard ? 52.0f : 40.0f;
    const float btnStride = hasSummaryCard ? 62.0f : 46.0f;

    setSans(vg);
    for (int i = 0; i < static_cast<int>(actions.size()); ++i) {
        float ry = btnStartY + static_cast<float>(i) * btnStride;
        bool sel = (!focusOnSettingsNav_) && (settingsActionIdx_ == i);

        nvgBeginPath(vg);
        nvgRoundedRect(vg, btnX, ry, btnW, btnH, 12.0f);
        nvgFillColor(vg, sel
            ? (ui.isDaylight ? ui.accent : toNvg(pal.accent, 0.40f))
            : (actions[i].emphasize ? ui.itemActiveBg : ui.itemBg));
        nvgFill(vg);
        nvgStrokeColor(vg, sel ? ui.accent : (actions[i].emphasize ? nvgRGBAf(ui.accent.r, ui.accent.g, ui.accent.b, 0.45f) : ui.border));
        nvgStrokeWidth(vg, sel ? 1.5f : 1.0f);
        nvgStroke(vg);

        const NVGcolor lblCol = (sel && ui.isDaylight) ? ui.onAccent : ui.textPrimary;
        const NVGcolor valCol = sel ? ui.onAccent : ui.accent;

        nvgFontSize(vg, 15.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, lblCol);
        nvgText(vg, btnX + 16.0f, ry + btnH * 0.5f, actions[i].label.c_str(), nullptr);

        nvgFontSize(vg, 13.0f);
        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, valCol);
        nvgText(vg, btnX + btnW - 16.0f, ry + btnH * 0.5f, truncateUtf8(actions[i].value, 28).c_str(), nullptr);
    }

    if (qrMatchesCat) {
        const float qrCardW = 248.0f;
        const float qrCardH = 298.0f;
        const float qrCardX = rightX + rightW - qrCardW - 18.0f;
        const float qrCardY = topY + 128.0f;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, qrCardX, qrCardY, qrCardW, qrCardH, 16.0f);
        nvgFillColor(vg, ui.panelBgStrong);
        nvgFill(vg);
        nvgStrokeColor(vg, ui.accent);
        nvgStrokeWidth(vg, 1.2f);
        nvgStroke(vg);

        const float qrSize = 188.0f;
        const float pad = 10.0f;
        const float boxSize = qrSize + pad * 2.0f;
        const float bx = qrCardX + (qrCardW - boxSize) * 0.5f;
        const float by = qrCardY + 18.0f;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, bx, by, boxSize, boxSize, 12.0f);
        nvgFillColor(vg, nvgRGB(255, 255, 255));
        nvgFill(vg);
        if (ui.isDaylight) {
            nvgStrokeColor(vg, ui.borderStrong);
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);
        }

        nvgBeginPath(vg);
        nvgRect(vg, bx + pad, by + pad, qrSize, qrSize);
        nvgFillPaint(vg, nvgImagePattern(vg, bx + pad, by + pad, qrSize, qrSize, 0.0f, app_.qrTextureHandle(), 1.0f));
        nvgFill(vg);

        const char* scanHint = (qr.provider == QrLoginProvider::Netease) ? "请用网易云音乐扫码"
            : (qr.provider == QrLoginProvider::QqMobile ? "请用手机 QQ 扫码" : "请用手机微信扫码");
        nvgFontSize(vg, 13.5f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, qrCardX + qrCardW * 0.5f, by + boxSize + 14.0f, scanHint, nullptr);

        nvgFontSize(vg, 11.8f);
        nvgFillColor(vg, ui.accent);
        nvgText(vg, qrCardX + qrCardW * 0.5f, by + boxSize + 38.0f, truncateUtf8(qr.message, 18).c_str(), nullptr);
    }
}

void FoliaRootView::drawHomeSurface(NVGcontext* vg, float width, float height, float dt, float stageMix, bool hideDockCover) {
    const float contentFade = (stageMix <= 0.002f) ? 1.0f : smoothstep01(0.68f, 0.0f, stageMix);
    const float chromeFade = (stageMix <= 0.002f) ? 1.0f : smoothstep01(0.54f, 0.0f, stageMix);

    // 1. Center library content recedes gently backward & dissolves upward when entering Stage
    if (contentFade > 0.004f) {
        nvgSave(vg);
        homeLayerAlpha_ = contentFade;
        if (stageMix > 0.002f) {
            const float sc = 1.0f - 0.065f * stageMix;
            const float ty = -16.0f * stageMix;
            nvgGlobalAlpha(vg, contentFade);
            nvgTranslate(vg, width * 0.5f, height * 0.46f + ty);
            nvgScale(vg, sc, sc);
            nvgTranslate(vg, -width * 0.5f, -height * 0.46f);
        }

        if (app_.homeGroup() == HomeGroup::Settings) {
            drawSettingsSurface(vg, width, height);
        } else if (app_.isCollectionDetailOpen()) {
            drawCollectionDetailView(vg, width, height);
        } else {
            drawOnlineSubTabs(vg, width, dt);
            if (app_.isGridMapOpen()) {
                drawGridMapOverview(vg, width, height);
            } else {
                drawCoverFlowCarousel(vg, width, height, dt);
            }
        }
        nvgRestore(vg);
    }

    // 2. Top Nav slides gracefully upward; Bottom Dock slides gracefully downward
    if (chromeFade > 0.004f) {
        nvgSave(vg);
        homeLayerAlpha_ = chromeFade;
        if (chromeFade < 0.998f) {
            nvgGlobalAlpha(vg, chromeFade);
            nvgTranslate(vg, 0.0f, -26.0f * (1.0f - chromeFade));
        }
        drawHomeTopNav(vg, width, dt);
        nvgRestore(vg);

        nvgSave(vg);
        homeLayerAlpha_ = chromeFade;
        if (chromeFade < 0.998f) {
            nvgGlobalAlpha(vg, chromeFade);
            nvgTranslate(vg, 0.0f, 34.0f * (1.0f - chromeFade));
        }
        drawBottomDock(vg, width, height, hideDockCover);
        nvgRestore(vg);
    }

    homeLayerAlpha_ = 1.0f;
}

void FoliaRootView::drawSharedHeroCoverFlight(
    NVGcontext* vg,
    float /*width*/,
    float height,
    float stageMix,
    const ThemePalette& pal) {
    const int tex = app_.coverTextureHandle();
    if (tex <= 0) return;

    const auto ui = makeUiTokens(pal);
    const float u = std::clamp(stageMix, 0.0f, 1.0f);
    const float arcLift = -26.0f * std::sin(u * kPi);

    // Exact start anchor: Home Bottom Dock 40x40 circular cover
    const float sSize = 40.0f;
    const float sCx = 40.0f + sSize * 0.5f;
    const float sCy = (height - 67.0f) + sSize * 0.5f;

    // Exact end anchor: Classic Stage hero album art
    const float eSize = std::min(300.0f, height * 0.42f);
    const float eCx = 88.0f + eSize * 0.5f;
    const float eCy = (height - eSize) * 0.44f + eSize * 0.5f;

    const float curSize = sSize + (eSize - sSize) * u;
    const float curCx = sCx + (eCx - sCx) * u;
    const float curCy = sCy + (eCy - sCy) * u + arcLift;
    const float curX = curCx - curSize * 0.5f;
    const float curY = curCy - curSize * 0.5f;
    const float curRad = 20.0f; // Morphs naturally from 40px circle (r=20) into 300px rounded square (r=20)!

    nvgSave(vg);

    // Mid-flight luminous ambient halo matching album accent
    const float haloPulse = std::sin(u * kPi);
    if (haloPulse > 0.02f) {
        NVGpaint aura = nvgBoxGradient(
            vg, curX - 6.0f, curY - 6.0f, curSize + 12.0f, curSize + 12.0f,
            curRad + 6.0f, 34.0f,
            nvgRGBAf(ui.accent.r, ui.accent.g, ui.accent.b, haloPulse * (ui.isDaylight ? 0.14f : 0.24f)),
            nvgRGBAf(ui.accent.r, ui.accent.g, ui.accent.b, 0.0f));
        nvgBeginPath(vg);
        nvgRect(vg, curX - 42.0f, curY - 42.0f, curSize + 84.0f, curSize + 84.0f);
        nvgFillPaint(vg, aura);
        nvgFill(vg);
    }

    // Soft elevation drop shadow smoothly growing from dock flush to Classic hero depth
    const float shBlur = 10.0f + 28.0f * u;
    const float shOffY = 3.0f + 9.0f * u;
    const int shAlpha = ui.isDaylight
        ? static_cast<int>(18.0f + 30.0f * u)
        : static_cast<int>(45.0f + 100.0f * u);
    NVGpaint shadow = nvgBoxGradient(
        vg, curX, curY + shOffY, curSize, curSize, curRad + 2.0f, shBlur,
        ui.isDaylight ? nvgRGBA(15, 23, 42, shAlpha) : nvgRGBA(0, 0, 0, shAlpha),
        ui.isDaylight ? nvgRGBA(15, 23, 42, 0) : nvgRGBA(0, 0, 0, 0));
    nvgBeginPath(vg);
    nvgRect(vg, curX - 44.0f, curY - 26.0f, curSize + 88.0f, curSize + 94.0f);
    nvgFillPaint(vg, shadow);
    nvgFill(vg);

    nvgBeginPath(vg);
    nvgRoundedRect(vg, curX, curY, curSize, curSize, curRad);
    nvgFillPaint(vg, nvgImagePattern(vg, curX, curY, curSize, curSize, 0.0f, tex, 1.0f));
    nvgFill(vg);

    nvgStrokeColor(vg, ui.isDaylight ? ui.borderStrong : nvgRGBA(255, 255, 255, 42));
    nvgStrokeWidth(vg, 1.2f);
    nvgStroke(vg);
    nvgRestore(vg);
}

void FoliaRootView::drawBottomDock(NVGcontext* vg, float width, float height, bool hideCover) {
    const auto pal = app_.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto track = app_.currentTrack();
    const float barY = height - 74.0f;
    const float barH = 54.0f;

    // 1. Floating Player Capsule (centered-left, matching Folia FloatingPlayerControls)
    const float fpX = 32.0f;
    const float fpW = width - 344.0f;

    if (ui.isDaylight) {
        NVGpaint dockSh = nvgBoxGradient(
            vg, fpX, barY + 4.0f, fpW, barH, 27.0f, 18.0f,
            nvgRGBA(15, 23, 42, 26), nvgRGBA(0, 0, 0, 0));
        nvgBeginPath(vg);
        nvgRect(vg, fpX - 18.0f, barY - 12.0f, fpW + 36.0f, barH + 30.0f);
        nvgFillPaint(vg, dockSh);
        nvgFill(vg);
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, fpX, barY, fpW, barH, 27.0f);
    nvgFillColor(vg, ui.panelBgStrong);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.borderStrong);
    nvgStrokeWidth(vg, 1.0f);
    nvgStroke(vg);

    // Circular cover avatar inside floating player (hidden while Shared-Element Hero Cover is flying)
    if (!hideCover) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, fpX + 8.0f, barY + 7.0f, 40.0f, 40.0f, 20.0f);
        if (app_.coverTextureHandle() > 0) {
            nvgFillPaint(vg, nvgImagePattern(vg, fpX + 8.0f, barY + 7.0f, 40.0f, 40.0f, 0.0f, app_.coverTextureHandle(), 1.0f));
        } else {
            nvgFillColor(vg, ui.isDaylight ? ui.accent : toNvg(pal.orbPrimary, 0.85f));
        }
        nvgFill(vg);
        nvgStrokeColor(vg, ui.border);
        nvgStrokeWidth(vg, 1.0f);
        nvgStroke(vg);
    }

    setSans(vg);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    nvgFontSize(vg, 14.5f);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, fpX + 60.0f, barY + 9.0f, track ? truncateUtf8(track->title, 22).c_str() : "浮叶音乐 · 辞曲新境", nullptr);

    nvgFontSize(vg, 11.8f);
    nvgFillColor(vg, ui.textSecondary);
    nvgText(vg, fpX + 60.0f, barY + 30.0f, track ? truncateUtf8(track->artist, 22).c_str() : "点按封面进入歌单  ·  [ZR] 沉浸歌词舞台", nullptr);

    // Live network loading / cache status pill (positioned cleanly to the left of mini progress bar)
    const float pBarX = fpX + fpW - 256.0f;
    const float pBarW = 148.0f;
    if (track && pBarX > fpX + 340.0f) {
        const BgNetState ns = app_.playbackNetState();
        const std::uint8_t bufPct = app_.playbackBufferPercent();
        const std::uint16_t spd = app_.playbackNetSpeedKBps();
        const std::uint8_t retry = app_.playbackRetryCount();

        std::string badgeTxt;
        NVGcolor dotCol = ui.accent;
        if (ns == BgNetState::CachedLocal) {
            badgeTxt = "缓存直播";
            dotCol = ui.isDaylight ? nvgRGB(22, 163, 74) : nvgRGB(74, 222, 128);
        } else if (ns == BgNetState::ResolvingUrl) {
            badgeTxt = "解析直链...";
            dotCol = nvgRGB(245, 180, 66);
        } else if (ns == BgNetState::Connecting) {
            badgeTxt = "连接中...";
            dotCol = nvgRGB(245, 180, 66);
        } else if (ns == BgNetState::Buffering) {
            char b[48];
            if (spd > 0) std::snprintf(b, sizeof(b), "缓冲 %u%% · %uKB/s", bufPct, spd);
            else if (bufPct > 0) std::snprintf(b, sizeof(b), "缓冲 %u%%", bufPct);
            else std::snprintf(b, sizeof(b), "缓冲中...");
            badgeTxt = b;
            dotCol = nvgRGB(245, 180, 66);
        } else if (ns == BgNetState::Reconnecting) {
            char b[48];
            if (retry > 0) std::snprintf(b, sizeof(b), "重连中(%u/3)", retry);
            else std::snprintf(b, sizeof(b), "重连中...");
            badgeTxt = b;
            dotCol = nvgRGB(251, 146, 60);
        } else if (ns == BgNetState::RefreshingUrl) {
            badgeTxt = "刷新直链...";
            dotCol = nvgRGB(251, 146, 60);
        } else if (ns == BgNetState::NetError) {
            badgeTxt = "网络异常";
            dotCol = nvgRGB(239, 68, 68);
        } else if (ns == BgNetState::StreamError) {
            badgeTxt = "无法播放";
            dotCol = nvgRGB(239, 68, 68);
        } else if (ns == BgNetState::Streaming && (spd > 0 || (app_.cacheLimitMb() > 0 && bufPct < 100))) {
            char b[48];
            if (spd > 0) std::snprintf(b, sizeof(b), "缓存 %u%% · %uKB/s", bufPct, spd);
            else std::snprintf(b, sizeof(b), "缓存 %u%%", bufPct);
            badgeTxt = b;
            dotCol = ui.accent;
        }

        if (!badgeTxt.empty()) {
            nvgFontSize(vg, 11.2f);
            const float tw = nvgTextBounds(vg, 0.0f, 0.0f, badgeTxt.c_str(), nullptr, nullptr);
            const float pillW = std::min(176.0f, tw + 26.0f);
            const float pillH = 22.0f;
            const float pillX = pBarX - 16.0f - pillW;
            const float pillY = barY + (barH - pillH) * 0.5f;

            nvgBeginPath(vg);
            nvgRoundedRect(vg, pillX, pillY, pillW, pillH, pillH * 0.5f);
            nvgFillColor(vg, nvgRGBAf(dotCol.r, dotCol.g, dotCol.b, ui.isDaylight ? 0.14f : 0.18f));
            nvgFill(vg);
            nvgStrokeColor(vg, nvgRGBAf(dotCol.r, dotCol.g, dotCol.b, 0.45f));
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);

            nvgBeginPath(vg);
            nvgCircle(vg, pillX + 10.5f, pillY + pillH * 0.5f, 3.2f);
            nvgFillColor(vg, dotCol);
            nvgFill(vg);

            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, ui.isDaylight ? dotCol : nvgRGBA(245, 248, 255, 236));
            nvgText(vg, pillX + 18.0f, pillY + pillH * 0.5f, badgeTxt.c_str(), nullptr);
        }
    }

    // Mini progress bar inside capsule (center-right)
    const double curSec = app_.playbackPositionSec();
    const double durSec = std::max(1.0, app_.playbackDurationSec());
    const float prog = static_cast<float>(std::clamp(curSec / durSec, 0.0, 1.0));
    if (pBarX > fpX + 300.0f) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, pBarX, barY + 25.0f, pBarW, 4.0f, 2.0f);
        nvgFillColor(vg, ui.trackBg);
        nvgFill(vg);

        if (prog > 0.005f) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, pBarX, barY + 25.0f, pBarW * prog, 4.0f, 2.0f);
            nvgFillColor(vg, ui.trackFill);
            nvgFill(vg);
        }
    }

    // Play/Pause crisp high-contrast circle button inside FloatingPlayer (pure NanoVG vector icon)
    const float ppCx = fpX + fpW - 42.0f;
    const float ppCy = barY + barH * 0.5f;
    nvgBeginPath(vg);
    nvgCircle(vg, ppCx, ppCy, 18.0f);
    nvgFillColor(vg, ui.playBtnBg);
    nvgFill(vg);
    if (app_.isPlaybackPlaying()) {
        drawPauseIcon(vg, ppCx, ppCy, 14.5f, ui.playBtnFg);
    } else {
        drawPlayIcon(vg, ppCx, ppCy, 14.5f, ui.playBtnFg);
    }

    // 2. Bottom-Right Folia SwitcherPill (matches SwitcherPill.tsx: AccountPicture + corner badge + Stage '>' + Panel 'Y')
    const float swW = 276.0f;
    const float swX = width - swW - 24.0f;
    if (ui.isDaylight) {
        NVGpaint swSh = nvgBoxGradient(
            vg, swX, barY + 4.0f, swW, barH, 27.0f, 18.0f,
            nvgRGBA(15, 23, 42, 26), nvgRGBA(0, 0, 0, 0));
        nvgBeginPath(vg);
        nvgRect(vg, swX - 18.0f, barY - 12.0f, swW + 36.0f, barH + 30.0f);
        nvgFillPaint(vg, swSh);
        nvgFill(vg);
    }
    nvgBeginPath(vg);
    nvgRoundedRect(vg, swX, barY, swW, barH, 27.0f);
    nvgFillColor(vg, ui.panelBgStrong);
    nvgFill(vg);
    nvgStrokeColor(vg, switcherPopoverOpen_ ? ui.accent : ui.borderStrong);
    nvgStrokeWidth(vg, 1.1f);
    nvgStroke(vg);

    const bool isQq = (app_.activeOnlineSource() == SourceId::QQ);
    const auto activeAcc = app_.activeOnlineAccount();
    // Real user circular avatar + bottom-right platform mark corner badge (folia-major PlatformMark.tsx)
    drawAccountAvatar(vg, swX + 27.0f, barY + 27.0f, 18.0f, activeAcc, isQq, true, ui.avatarRing);

    setSans(vg);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
    nvgFontSize(vg, 13.0f);
    nvgFillColor(vg, ui.textPrimary);
    nvgText(vg, swX + 54.0f, barY + 10.0f, isQq ? "QQ 音乐" : "网易云音乐", nullptr);
    nvgFontSize(vg, 11.2f);
    nvgFillColor(vg, ui.textSecondary);
    nvgText(vg, swX + 54.0f, barY + 30.0f,
            activeAcc.loggedIn ? truncateUtf8(activeAcc.nickname, 9).c_str() : "点击切换/登录", nullptr);

    // Divider 1
    nvgBeginPath(vg);
    nvgMoveTo(vg, swX + 176.0f, barY + 14.0f);
    nvgLineTo(vg, swX + 176.0f, barY + barH - 14.0f);
    nvgStrokeColor(vg, ui.divider);
    nvgStroke(vg);

    // Back-to-Stage chevron button (vector ChevronRight matching SwitcherPill.tsx)
    drawChevronIcon(vg, swX + 199.0f, barY + barH * 0.5f, 13.0f, true, ui.textPrimary, 2.1f);

    // Circular UnifiedPanel handle on far right (aligned with stage_.hitTestPanelHandle at width-48, height-46)
    const float hx = width - 48.0f;
    const float hy = height - 46.0f;
    nvgBeginPath(vg);
    nvgCircle(vg, hx, hy, 21.0f);
    nvgFillColor(vg, app_.isPanelOpen() ? ui.accent : ui.handleBg);
    nvgFill(vg);
    nvgFontSize(vg, 14.0f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, app_.isPanelOpen() ? ui.onAccent : ui.handleFg);
    nvgText(vg, hx, hy, app_.isPanelOpen() ? "×" : "Y", nullptr);
}

void FoliaRootView::drawSwitcherPopover(NVGcontext* vg, float width, float height) {
    const auto pal = app_.blendedPalette();
    const auto ui = makeUiTokens(pal);
    const auto ncm = app_.neteaseAccount();
    const auto qq = app_.qqAccount();
    const float popW = 276.0f;
    const float popH = 214.0f;
    const float popX = width - popW - 24.0f;
    const float popY = height - 84.0f - popH;

    if (ui.isDaylight) {
        NVGpaint psh = nvgBoxGradient(
            vg, popX, popY + 6.0f, popW, popH, 18.0f, 26.0f,
            nvgRGBA(15, 23, 42, 36), nvgRGBA(0, 0, 0, 0));
        nvgBeginPath(vg);
        nvgRect(vg, popX - 24.0f, popY - 18.0f, popW + 48.0f, popH + 48.0f);
        nvgFillPaint(vg, psh);
        nvgFill(vg);
    }

    nvgBeginPath(vg);
    nvgRoundedRect(vg, popX, popY, popW, popH, 18.0f);
    nvgFillColor(vg, ui.panelBgStrong);
    nvgFill(vg);
    nvgStrokeColor(vg, ui.accent);
    nvgStrokeWidth(vg, 1.2f);
    nvgStroke(vg);

    struct SwItem { std::string title; std::string sub; bool active; bool online; NVGcolor badge; };
    std::vector<SwItem> items = {
        {
            "网易云音乐",
            ncm.loggedIn ? ("已登录 · " + ncm.nickname) : "未登录 · 点击切源或扫码",
            app_.activeOnlineSource() == SourceId::Netease,
            ncm.loggedIn,
            nvgRGB(230, 57, 70)
        },
        {
            "QQ 音乐",
            qq.loggedIn ? ("已登录 · " + qq.nickname) : "未登录 · QQ/微信扫码",
            app_.activeOnlineSource() == SourceId::QQ,
            qq.loggedIn,
            nvgRGB(34, 197, 94)
        },
        {
            "账号中心与扫码登录 →",
            "网易云 / QQ / 微信 / Navidrome",
            false,
            false,
            ui.accent
        },
    };

    setSans(vg);
    for (int i = 0; i < 3; ++i) {
        const float ry = popY + 12.0f + static_cast<float>(i) * 58.0f;
        const bool focused = (i == switcherFocusIdx_);
        nvgBeginPath(vg);
        nvgRoundedRect(vg, popX + 10.0f, ry, popW - 20.0f, 50.0f, 12.0f);
        nvgFillColor(vg, focused ? ui.itemActiveBg : (items[i].active ? ui.itemAltBg : ui.itemBg));
        nvgFill(vg);
        if (focused) {
            nvgStrokeColor(vg, ui.accent);
            nvgStrokeWidth(vg, 1.4f);
            nvgStroke(vg);
        }

        if (i == 0) {
            drawAccountAvatar(vg, popX + 32.0f, ry + 25.0f, 15.0f, ncm, false, true, ui.avatarRing);
        } else if (i == 1) {
            drawAccountAvatar(vg, popX + 32.0f, ry + 25.0f, 15.0f, qq, true, true, ui.avatarRing);
        } else {
            nvgBeginPath(vg);
            nvgCircle(vg, popX + 32.0f, ry + 25.0f, 13.0f);
            nvgFillColor(vg, items[i].badge);
            nvgFill(vg);
            drawChevronIcon(vg, popX + 32.0f, ry + 25.0f, 10.0f, true, nvgRGB(255, 255, 255), 2.0f);
        }

        setSans(vg);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFontSize(vg, 14.0f);
        nvgFillColor(vg, ui.textPrimary);
        nvgText(vg, popX + 56.0f, ry + 8.0f, items[i].title.c_str(), nullptr);

        nvgFontSize(vg, 11.5f);
        nvgFillColor(vg, ui.textSecondary);
        nvgText(vg, popX + 56.0f, ry + 28.0f, truncateUtf8(items[i].sub, 17).c_str(), nullptr);

        if (items[i].active) {
            drawCheckIcon(vg, popX + popW - 24.0f, ry + 25.0f, 12.0f, ui.accent);
        }
    }

    // Subtle controller hint footer inside popover
    nvgFontSize(vg, 10.8f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, ui.textMuted);
    nvgText(vg, popX + popW * 0.5f, popY + popH - 14.0f, "[↑/↓] 选择  ·  [A] 确认  ·  [R3] 一键换源", nullptr);
}

void FoliaRootView::handleTouchPoint(float px, float py) {
    const float w = getWidth();
    const float h = getHeight();

    // 1. SwitcherPill Popover takes top priority when open
    if (switcherPopoverOpen_ && app_.currentSurface() == AppSurface::Home) {
        const float popW = 276.0f;
        const float popH = 214.0f;
        const float popX = w - popW - 24.0f;
        const float popY = h - 84.0f - popH;
        switcherPopoverOpen_ = false;
        if (px >= popX && px <= popX + popW && py >= popY && py <= popY + popH) {
            int row = static_cast<int>((py - (popY + 12.0f)) / 58.0f);
            if (row >= 0 && row <= 2) {
                activateSwitcherRow(row);
            } else {
                app_.playUiSound(UiSound::Back);
            }
            return;
        }
        app_.playUiSound(UiSound::Back);
        return;
    }

    // 2. UnifiedPanel circular handle (width-48, height-46)
    if (stage_.hitTestPanelHandle(px, py, w, h)) {
        const bool willOpen = !app_.isPanelOpen();
        app_.togglePanel();
        app_.playUiSound(willOpen ? UiSound::PanelOpen : UiSound::Back);
        return;
    }

    if (panel_.handleTouch(px, py, w, h, app_)) {
        return;
    }

    if (app_.isPanelOpen()) {
        app_.setPanelOpen(false);
        app_.playUiSound(UiSound::Back);
        return;
    }

    // 3. Fullscreen Lyric Stage hit-testing
    if (app_.currentSurface() == AppSurface::Stage) {
        if (stage_.hitTestBackButton(px, py)) {
            app_.setSurface(AppSurface::Home);
            return;
        }
        if (px >= w - 280.0f && px <= w - 20.0f && py >= 18.0f && py <= 66.0f) {
            app_.cycleVisualizerStyle(1);
            app_.playUiSound(UiSound::SliderTick);
            return;
        }
        if (stage_.hitTestPlayPause(px, py, w, h)) {
            app_.playUiSound(UiSound::Click);
            app_.togglePause();
            return;
        }
        double ratio = 0.0;
        if (stage_.hitTestProgressBar(px, py, w, h, ratio)) {
            app_.seekAbsolute(ratio * app_.playbackDurationSec());
            app_.playUiSound(UiSound::SliderTick);
            return;
        }
        return;
    }

    // 4. Home Top Primary Capsule (5 direct tabs: NetEase / QQ / Local / Navidrome / Settings)
    const TopNavLayout topNav(w);
    if (py >= TopNavLayout::kTrayY - 6.0f && py <= TopNavLayout::kTrayY + TopNavLayout::kTrayH + 6.0f
        && px >= topNav.trayX && px <= topNav.trayX + topNav.trayW) {
        for (int i = 0; i < TopNavLayout::kTabCount; ++i) {
            if (px >= topNav.tabX[i] && px <= topNav.tabX[i] + TopNavLayout::kTabWidths[i]) {
                selectTopTabIndex(i);
                return;
            }
        }
        return;
    }

    // Top-right Search Capsule
    if (py >= TopNavLayout::kTrayY - 6.0f && py <= TopNavLayout::kTrayY + TopNavLayout::kTrayH + 6.0f
        && px >= topNav.searchX - 4.0f && px <= topNav.searchX + topNav.searchW + 4.0f) {
        app_.playUiSound(UiSound::Click);
        openSearchKeyboard();
        return;
    }

    // 5. Bottom Dock (FloatingPlayer + SwitcherPill)
    const float barY = h - 74.0f;
    const float barH = 54.0f;
    if (py >= barY - 6.0f && py <= barY + barH + 8.0f) {
        const float fpX = 32.0f;
        const float fpW = w - 344.0f;
        const float swW = 276.0f;
        const float swX = w - swW - 24.0f;

        // Play/Pause circle inside FloatingPlayer
        const float ppCx = fpX + fpW - 42.0f;
        const float ppCy = barY + barH * 0.5f;
        if ((px - ppCx) * (px - ppCx) + (py - ppCy) * (py - ppCy) <= 24.0f * 24.0f) {
            app_.playUiSound(UiSound::Click);
            app_.togglePause();
            return;
        }
        // Rest of FloatingPlayer -> enter Fullscreen Lyric Stage
        if (px >= fpX && px <= fpX + fpW) {
            app_.setSurface(AppSurface::Stage);
            return;
        }
        // SwitcherPill left area -> open Quick Platform Switcher Popover
        if (px >= swX && px < swX + 176.0f) {
            switcherPopoverOpen_ = true;
            switcherFocusIdx_ = (app_.activeOnlineSource() == SourceId::QQ) ? 1 : 0;
            app_.playUiSound(UiSound::PanelOpen);
            return;
        }
        // SwitcherPill '>' button -> enter Fullscreen Lyric Stage
        if (px >= swX + 176.0f && px < w - 72.0f) {
            app_.setSurface(AppSurface::Stage);
            return;
        }
        return;
    }

    // 6. Settings Center hit-testing
    if (app_.homeGroup() == HomeGroup::Settings) {
        const float leftX = 32.0f;
        const float topY = 76.0f;
        const float leftW = 304.0f;
        const float contentH = h - 170.0f;
        const float rightX = leftX + leftW + 20.0f;
        const float rightW = w - rightX - 32.0f;

        if (px >= leftX + 6.0f && px <= leftX + leftW - 6.0f && py >= topY + 48.0f && py < topY + contentH - 6.0f) {
            int row = static_cast<int>((py - (topY + 48.0f)) / 76.0f);
            if (row >= 0 && row < 4) {
                const bool changed = (settingsCategoryIdx_ != row);
                settingsCategoryIdx_ = row;
                settingsActionIdx_ = 0;
                focusOnSettingsNav_ = false;
                app_.playUiSound(changed ? UiSound::TabSwitch : UiSound::FocusChange);
            }
            return;
        }
        const auto qr = app_.qrSessionSnapshot();
        const bool qrMatchesCat = (app_.qrTextureHandle() > 0) &&
            (qr.status == QrLoginStatus::WaitingScan || qr.status == QrLoginStatus::WaitingConfirm) &&
            ((settingsCategoryIdx_ == 0 && qr.provider == QrLoginProvider::Netease) ||
             (settingsCategoryIdx_ == 1 && (qr.provider == QrLoginProvider::QqMobile || qr.provider == QrLoginProvider::QqWechat)));
        const float btnX = rightX + 18.0f;
        const float btnW = qrMatchesCat ? (rightW - 300.0f) : (rightW - 36.0f);
        const float btnStartY = (settingsCategoryIdx_ == 3) ? (topY + 46.0f) : (topY + 128.0f);
        if (px >= btnX && px <= btnX + btnW && py >= btnStartY && py < topY + contentH - 6.0f) {
            const float stride = (settingsCategoryIdx_ == 3) ? 46.0f : 62.0f;
            int row = static_cast<int>((py - btnStartY) / stride);
            if (row >= 0 && row < settingsActionCount(settingsCategoryIdx_)) {
                focusOnSettingsNav_ = false;
                settingsActionIdx_ = row;
                activateSettingsAction(settingsCategoryIdx_, row);
            }
        }
        return;
    }

    // 7. Collection / Search Detail View (GridView) hit-testing
    if (app_.isCollectionDetailOpen()) {
        const float leftX = 32.0f;
        const float topY = 74.0f;
        const float leftW = 320.0f;
        const float contentH = h - 168.0f;
        const float rightX = leftX + leftW + 20.0f;
        const float rightW = w - rightX - 32.0f;

        // Back button
        if (px >= leftX + 8.0f && px <= leftX + 132.0f && py >= topY + 8.0f && py <= topY + 54.0f) {
            app_.playUiSound(UiSound::Back);
            app_.closeCollectionDetail();
            return;
        }
        // Play All & Shuffle buttons
        const float actY = topY + contentH - 64.0f;
        if (py >= actY - 6.0f && py <= actY + 50.0f) {
            auto tracks = app_.detailTracksSnapshot();
            if (!tracks.empty()) {
                if (px >= leftX + 12.0f && px <= leftX + 188.0f) {
                    app_.playQueue(tracks, 0);
                    app_.setSurface(AppSurface::Stage);
                    return;
                }
                if (px >= leftX + 190.0f && px <= leftX + 310.0f) {
                    app_.playQueueShuffled(tracks);
                    app_.setSurface(AppSurface::Stage);
                    return;
                }
            } else {
                app_.playUiSound(UiSound::FocusError);
            }
        }
        // Track list rows
        if (px >= rightX + 8.0f && px <= rightX + rightW - 8.0f && py >= topY + 50.0f && py < topY + contentH - 6.0f) {
            const float rowStride = 58.0f;
            const int maxTr = std::max(1, static_cast<int>((contentH - 60.0f) / rowStride));
            const int trStart = std::max(0, selectedDetailTrackIdx_ - maxTr / 2);
            const int row = static_cast<int>((py - (topY + 50.0f)) / rowStride);
            const int idx = trStart + row;
            auto tracks = app_.detailTracksSnapshot();
            if (idx >= 0 && idx < static_cast<int>(tracks.size())) {
                selectedDetailTrackIdx_ = idx;
                app_.playQueue(tracks, idx);
                app_.setSurface(AppSurface::Stage);
            }
        }
        return;
    }

    // 8. Second-tier Sub-Tabs ("全部总览" | "歌单" | "推荐" | "专辑")
    const bool isOnline = (app_.homeGroup() == HomeGroup::Online);
    const SubTabLayout subNav(w, isOnline);
    if (py >= SubTabLayout::kBarY - 6.0f && py <= SubTabLayout::kBarY + SubTabLayout::kBarH + 6.0f
        && px >= subNav.barX && px <= subNav.barX + subNav.barW) {
        if (!isOnline || px < subNav.divX) {
            const bool willOpen = !app_.isGridMapOpen();
            app_.toggleGridMap();
            gridMapScrollRow_ = 0;
            app_.playUiSound(willOpen ? UiSound::PanelOpen : UiSound::Back);
        } else {
            for (int i = 0; i < 3; ++i) {
                if (px >= subNav.subX[i] && px <= subNav.subX[i] + SubTabLayout::kSubW) {
                    const bool changed = app_.isGridMapOpen() || (static_cast<int>(app_.onlineSubTab()) != i);
                    app_.setGridMapOpen(false);
                    app_.setOnlineSubTab(static_cast<OnlineSubTab>(i));
                    focusedCardIdx_ = 0;
                    carouselPos_ = 0.0f;
                    app_.playUiSound(changed ? UiSound::TabSwitch : UiSound::FocusChange);
                    break;
                }
            }
        }
        return;
    }

    // 9. GridMap Overview hit-testing
    auto cards = app_.homeCardsSnapshot();
    const int n = static_cast<int>(cards.size());
    if (app_.isGridMapOpen()) {
        const float padX = 44.0f;
        const float startY = 114.0f;
        const float availW = w - padX * 2.0f;
        const float gap = 20.0f;
        const float cellW = (availW - gap * 3.0f) / 4.0f;
        const float cellH = 236.0f;
        if (px >= padX && px <= w - padX && py >= startY && py <= startY + cellH * 2.0f + 16.0f) {
            int col = std::clamp(static_cast<int>((px - padX) / (cellW + gap)), 0, 3);
            int row = (py < startY + cellH + 8.0f) ? 0 : 1;
            int idx = (gridMapScrollRow_ + row) * 4 + col;
            if (idx >= 0 && idx < n) {
                app_.playUiSound(UiSound::Click);
                focusedCardIdx_ = idx;
                carouselPos_ = static_cast<float>(idx);
                selectedDetailTrackIdx_ = 0;
                app_.openCollectionAsync(cards[idx]);
            }
        }
        return;
    }

    // 10. 3D CoverFlow Carousel hit-testing
    const float cx = w * 0.5f;
    const float cy = h * 0.455f;
    if (cards.empty()) {
        // Empty-state CTA button
        if (px >= cx - 120.0f && px <= cx + 120.0f && py >= cy + 20.0f && py <= cy + 88.0f) {
            app_.playUiSound(UiSound::Click);
            if (app_.homeGroup() == HomeGroup::Local) {
                app_.rescanLocalLibraryAsync();
            } else {
                settingsCategoryIdx_ = (app_.homeGroup() == HomeGroup::Navidrome) ? 2
                    : (app_.activeOnlineSource() == SourceId::QQ ? 1 : 0);
                settingsActionIdx_ = 0;
                app_.setHomeGroup(HomeGroup::Settings);
            }
        }
        return;
    }

    if (py >= 115.0f && py <= h - 90.0f) {
        // Center card + title area -> open Collection Detail!
        if (px >= cx - 150.0f && px <= cx + 150.0f) {
            if (focusedCardIdx_ >= 0 && focusedCardIdx_ < n) {
                app_.playUiSound(UiSound::Click);
                selectedDetailTrackIdx_ = 0;
                app_.openCollectionAsync(cards[focusedCardIdx_]);
            }
            return;
        }
        // Left side -> previous card
        if (px < cx - 150.0f) {
            const int prev = focusedCardIdx_;
            focusedCardIdx_ = std::max(0, focusedCardIdx_ - 1);
            app_.playUiSound(focusedCardIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            return;
        }
        // Right side -> next card
        if (px > cx + 150.0f) {
            const int prev = focusedCardIdx_;
            focusedCardIdx_ = std::min(n - 1, focusedCardIdx_ + 1);
            app_.playUiSound(focusedCardIdx_ != prev ? UiSound::FocusChange : UiSound::FocusError);
            return;
        }
    }
}

} // namespace folia::app
