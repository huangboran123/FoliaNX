#include "folia/app/folia_app.hpp"
#include "folia/app/folia_home_view.hpp"

#include <borealis.hpp>
#include <nanovg.h>

#include <cstdio>

namespace {

void wireFontFallbacks(NVGcontext* vg, int baseFontId, const int* fallbacks, std::size_t count) {
    if (!vg || baseFontId < 0) return;
    for (std::size_t i = 0; i < count; ++i) {
        if (fallbacks[i] >= 0 && fallbacks[i] != baseFontId) {
            nvgAddFallbackFontId(vg, baseFontId, fallbacks[i]);
        }
    }
}

} // namespace

int main(int /*argc*/, char* /*argv*/[]) {
    brls::Logger::setLogLevel(brls::LogLevel::LOG_INFO);

    if (!brls::Application::init()) {
        std::fprintf(stderr, "FoliaNX: Borealis init failed\n");
        return 1;
    }

    brls::Application::createWindow("FoliaNX");
    brls::Application::setGlobalQuit(false);

    // Mount bundled NotoSansSC (UI/Classic/Lumiere), NotoSerifSC (Fume poetic serif),
    // and NotoSansKR (complete 11,172 Hangul syllables for Korean titles & lyrics).
    brls::Application::loadFontFromFile("sans", "romfs:/fonts/NotoSansSC.ttf");
    brls::Application::loadFontFromFile("serif", "romfs:/fonts/NotoSerifSC.ttf");
    brls::Application::loadFontFromFile("korean", "romfs:/fonts/NotoSansKR.ttf");

    // Register multi-script fallback chains onto BOTH "sans" and "serif" (NanoVG fallback lookup is non-recursive).
    // Covers Korean Hangul (bundled NotoSansKR + Switch PlSharedFontType_KO), Traditional/Ext CJK,
    // Japanese Kana/Kanji, Cyrillic, Latin, and Switch symbols across all views & all 8 lyric stages.
    if (NVGcontext* vg = brls::Application::getNVGContext()) {
        const int sansId = brls::Application::getFont("sans");
        const int serifId = brls::Application::getFont("serif");
        const int krBundledId = brls::Application::getFont("korean");
        const int krSysId = brls::Application::getFont(brls::FONT_KOREAN_REGULAR);
        const int tcSysId = brls::Application::getFont(brls::FONT_CHINESE_TRADITIONAL);
        const int scExtId = brls::Application::getFont(brls::FONT_CHINESE_SIMPLIFIED_EXT);
        const int stdSysId = brls::Application::getFont(brls::FONT_REGULAR);
        const int scSysId = brls::Application::getFont(brls::FONT_CHINESE_SIMPLIFIED);

        const int sansFallbacks[] = {krBundledId, krSysId, tcSysId, scExtId, stdSysId, scSysId};
        const int serifFallbacks[] = {krBundledId, krSysId, sansId, tcSysId, scExtId, stdSysId, scSysId};
        wireFontFallbacks(vg, sansId, sansFallbacks, sizeof(sansFallbacks) / sizeof(sansFallbacks[0]));
        wireFontFallbacks(vg, serifId, serifFallbacks, sizeof(serifFallbacks) / sizeof(serifFallbacks[0]));
    }

    folia::app::FoliaAppController controller;
    controller.initialize();

    brls::Application::pushActivity(new folia::app::FoliaRootActivity(controller), brls::TransitionAnimation::NONE);

    while (brls::Application::mainLoop()) {
    }

    controller.shutdown();
    return 0;
}
