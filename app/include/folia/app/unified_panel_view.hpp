#pragma once

#include "folia/app/folia_app.hpp"

#include <nanovg.h>

namespace folia::app {

// Direct port of Folia's UnifiedPanel (PanelShell + SongHeader + 5-tab TabDock)
// floating smoothly above the bottom-right circular PanelHandle.
class UnifiedPanelRenderer {
public:
    void draw(NVGcontext* vg, float width, float height, float dtSec, FoliaAppController& app);

    // Gamepad & touch interaction inside the open panel
    void moveFocus(int delta, FoliaAppController& app);
    void switchTab(int delta, FoliaAppController& app);
    void activateFocused(FoliaAppController& app);
    bool handleTouch(float px, float py, float width, float height, FoliaAppController& app);

private:
    void drawCoverTab(NVGcontext* vg, float x, float y, float w, float h, FoliaAppController& app);
    void drawControlsTab(NVGcontext* vg, float x, float y, float w, float h, FoliaAppController& app);
    void drawQueueTab(NVGcontext* vg, float x, float y, float w, float h, FoliaAppController& app);
    void drawLyricsTab(NVGcontext* vg, float x, float y, float w, float h, FoliaAppController& app);
    void drawAccountTab(NVGcontext* vg, float x, float y, float w, float h, FoliaAppController& app);

    float openAnim_ = 0.0f; // [0..1] smooth expansion above handle
    int selectedItem_ = 0;
};

} // namespace folia::app
