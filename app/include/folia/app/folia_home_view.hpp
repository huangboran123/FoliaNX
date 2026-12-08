#pragma once

#include "folia/app/fluid_renderer.hpp"
#include "folia/app/folia_app.hpp"
#include "folia/app/lyric_stage_view.hpp"
#include "folia/app/unified_panel_view.hpp"

#include <borealis.hpp>

#include <chrono>

namespace folia::app {

// Root full-screen Borealis View faithfully porting Folia's UI architecture:
// - 2-tier glass capsule navigation (Grid3DHomeTabs + OnlineGridTabs)
// - 3D CoverFlow Carousel (Grid3DSlider) with async real album/playlist covers
// - 4-column All-Collections Grid Overview (GridMap)
// - Collection / Album / Search Detail View (GridView) with Play All & Shuffle
// - Bottom Floating Player Capsule + SwitcherPill (instant NetEase/QQ switcher + Account Center)
// - Fullscreen Lyric Stage + UnifiedPanel over a continuous 60fps OpenGL Fluid background
class FoliaRootView final : public brls::View {
public:
    explicit FoliaRootView(FoliaAppController& app);
    ~FoliaRootView() override = default;

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style, brls::FrameContext* ctx) override;

private:
    void registerControllerActions();
    void openSearchKeyboard();
    void pollDirectTouch(float width, float height);

    void drawHomeSurface(NVGcontext* vg, float width, float height, float dt, float stageMix, bool hideDockCover);
    void drawHomeTopNav(NVGcontext* vg, float width, float dt);
    void drawOnlineSubTabs(NVGcontext* vg, float width, float dt);
    void drawCoverFlowCarousel(NVGcontext* vg, float width, float height, float dt);
    void drawGridMapOverview(NVGcontext* vg, float width, float height);
    void drawCollectionDetailView(NVGcontext* vg, float width, float height);
    void drawSettingsSurface(NVGcontext* vg, float width, float height);
    void drawBottomDock(NVGcontext* vg, float width, float height, bool hideCover = false);
    void drawSwitcherPopover(NVGcontext* vg, float width, float height);
    void drawSharedHeroCoverFlight(NVGcontext* vg, float width, float height, float stageMix, const ThemePalette& pal);
    void drawCoverArtCard(NVGcontext* vg, float x, float y, float size, float radius,
                          const std::string& coverUrl, CollectionKind kind, const std::string& label, float alpha = 1.0f);
    void drawAccountAvatar(NVGcontext* vg, float cx, float cy, float radius,
                           const AccountProfile& acc, bool isQq, bool showCornerBadge, NVGcolor ringColor);

    int activeTopTabIndex() const;
    void selectTopTabIndex(int idx);
    void activateSwitcherRow(int row);
    void activateSettingsAction(int category, int actionIdx);
    int settingsActionCount(int category) const;
    void syncNavDraftIfNeeded();
    void handleTouchPoint(float px, float py);
    void wakeChrome();

    FoliaAppController& app_;
    FluidBackgroundRenderer fluid_;
    LyricStageRenderer stage_;
    UnifiedPanelRenderer panel_;

    std::chrono::steady_clock::time_point lastTick_;
    float elapsedSec_ = 0.0f;
    float chromeIdleSec_ = 0.0f;

    // Critically-damped spring state for graceful Home <-> Immersive Stage transitions
    AppSurface lastObservedSurface_ = AppSurface::Home;
    float stageMix_ = 0.0f;      // 0.0 = Home, 1.0 = Stage
    float stageMixVel_ = 0.0f;
    float homeLayerAlpha_ = 1.0f;
    float stillBgMix_ = 0.0f;    // Smooth crossfade into zero-shader solid Still backdrop

    // CoverFlow & GridMap / Collection Detail cursors
    int focusedCardIdx_ = 0;
    float carouselPos_ = 0.0f; // Smooth spring-interpolated carousel index
    int gridMapScrollRow_ = 0;
    int selectedDetailTrackIdx_ = 0;
    bool switcherPopoverOpen_ = false;
    int switcherFocusIdx_ = 0; // Controller focus row inside SwitcherPopover (0: NetEase, 1: QQ, 2: Settings)

    // Smooth sliding pill indicators (matches Folia Framer Motion layoutId tabs)
    bool topPillInit_ = false;
    float topPillX_ = 0.0f;
    float topPillW_ = 92.0f;
    bool subPillInit_ = false;
    float subPillX_ = 0.0f;
    float subPillW_ = 68.0f;

    // Multi-platform Account & Settings Center state
    bool focusOnSettingsNav_ = false;
    int settingsCategoryIdx_ = 0; // 0: NetEase, 1: QQ, 2: Navidrome, 3: Preferences
    int settingsActionIdx_ = 0;
    NavidromeConfig navDraft_;
    bool navDraftLoaded_ = false;

    // Direct libnx 1280x720 touch tracking (bypasses Borealis docked windowScale/1.5 bug)
    bool touchActive_ = false;
    bool touchDragged_ = false;
    float touchStartX_ = 0.0f;
    float touchStartY_ = 0.0f;
    float touchLastX_ = 0.0f;
    float touchLastY_ = 0.0f;
    float rippleX_ = 0.0f;
    float rippleY_ = 0.0f;
    float rippleTimer_ = 0.0f;
};

class FoliaRootActivity final : public brls::Activity {
public:
    explicit FoliaRootActivity(FoliaAppController& app) : app_(app) {}
    brls::View* createContentView() override { return new FoliaRootView(app_); }

private:
    FoliaAppController& app_;
};

} // namespace folia::app
