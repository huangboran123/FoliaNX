#pragma once

#include "folia/amll_lyrics.hpp"
#include "folia/app/audio_engine.hpp"
#include "folia/audio_cache.hpp"
#include "folia/bg_ipc.hpp"
#include "folia/color_extractor.hpp"
#include "folia/http_client.hpp"
#include "folia/local_source.hpp"
#include "folia/music_source.hpp"
#include "folia/navidrome_source.hpp"
#include "folia/netease_source.hpp"
#include "folia/qq_source.hpp"
#include "folia/types.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__SWITCH__)
#include <pthread.h>
#endif

#include <nanovg.h>

namespace folia::app {

// Single persistent joinable worker thread with an explicit large stack on Switch.
// Avoids std::thread::detach() (which throws ENOSYS on devkitA64/libnx) and 64 KiB thread stack overflows.
class BackgroundWorker {
public:
    BackgroundWorker() = default;
    ~BackgroundWorker() { stop(); }

    BackgroundWorker(const BackgroundWorker&) = delete;
    BackgroundWorker& operator=(const BackgroundWorker&) = delete;

    void start(std::size_t stackBytes = 512 * 1024);
    void stop();
    void post(std::function<void()> task, bool clearPending = false);

private:
    void loop();
#if defined(__SWITCH__)
    static void* entry(void* arg);
    pthread_t thread_{};
#else
    std::thread thread_;
#endif
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    bool started_ = false;
    bool stopping_ = false;
};

struct DecodedCoverPixels {
    std::string url;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
    ThemePalette extractedPalette;
};

// Central application state & async coordinator for FoliaNX (mirrors folia-major's Grid3D + GridView + SwitcherPill model)
class FoliaAppController {
public:
    FoliaAppController();
    ~FoliaAppController();

    bool initialize();
    void shutdown();

    // Must be called once per frame on UI thread to upload new cover/QR/thumb textures & smoothly blend ThemePalette
    void tickOnUiThread(NVGcontext* vg, float dtSec);

    // Non-blocking async cover texture lookup for CoverFlow / GridMap / Collection Detail (UI thread only)
    int lookupOrRequestCover(const std::string& url);

    // Navigation & Folia UI state
    AppSurface currentSurface() const { return surface_; }
    void setSurface(AppSurface s) { surface_ = s; }
    void toggleSurface();

    // Folia 2-tier Home navigation
    HomeGroup homeGroup() const { return homeGroup_; }
    void setHomeGroup(HomeGroup group);

    SourceId activeOnlineSource() const { return activeOnlineSource_; }
    void setActiveOnlineSource(SourceId src);

    OnlineSubTab onlineSubTab() const { return onlineSubTab_; }
    void setOnlineSubTab(OnlineSubTab tab);

    bool isGridMapOpen() const { return gridMapOpen_; }
    void setGridMapOpen(bool open) { gridMapOpen_ = open; }
    void toggleGridMap() { gridMapOpen_ = !gridMapOpen_; }

    bool isCollectionDetailOpen() const { return collectionDetailOpen_; }
    void closeCollectionDetail();

    bool isPanelOpen() const { return panelOpen_; }
    void setPanelOpen(bool open) { panelOpen_ = open; }
    void togglePanel() { panelOpen_ = !panelOpen_; }
    PanelTab activePanelTab() const { return panelTab_; }
    void setActivePanelTab(PanelTab tab) { panelTab_ = tab; }

    VisualizerStyle visualizerStyle() const { return visualizerStyle_; }
    void cycleVisualizerStyle(int delta = 1);
    void setVisualizerStyle(VisualizerStyle style) { visualizerStyle_ = style; }

    BackgroundStyle backgroundStyle() const { return backgroundStyle_; }
    void cycleBackgroundStyle();

    NomandEffect nomandEffect() const { return nomandEffect_; }
    void cycleNomandEffect();

    // 6th background engine (Custom / upstream Url): local SD wallpaper or HTTPS image URL
    void reloadCustomBackgroundAsync(bool userTriggered = false);
    void setCustomBackgroundSource(const std::string& source);
    std::string customBackgroundSource() const;
    std::string customBackgroundLabel() const;
    std::uint64_t customBgRevision() const { return customBgRev_; }
    int customBgWidth() const { return customBgW_; }
    int customBgHeight() const { return customBgH_; }
    const std::vector<std::uint8_t>& customBgRgba() const { return customBgRgba_; }

    bool isDaylightMode() const { return daylightMode_; }
    void toggleDaylightMode();

    bool isUiSoundEnabled() const { return uiSoundEnabled_; }
    void toggleUiSound();
    void playUiSound(UiSound sound, float gain = 1.0f) { audio_.playUiSound(sound, gain); }

    bool isScreenOffMode() const { return screenOffMode_; }
    void setScreenOffMode(bool off);

    AudioQuality preferredQuality() const { return preferredQuality_; }
    void cycleAudioQuality();

    LoopMode loopMode() const { return loopMode_; }
    void cycleLoopMode();

    int lyricOffsetMs() const { return lyricOffsetMs_; }
    void adjustLyricOffsetMs(int deltaMs);

    // Unified playback facade: routes seamlessly to Atmosphère folia-sys when active,
    // or falls back automatically to built-in AudioEngine on emulators / standalone NRO.
    bool isBgSysmoduleConnected() const { return bgConnected_; }
    double playbackPositionSec() const;
    double playbackDurationSec() const;
    bool isPlaybackPlaying() const;
    bool isPlaybackPaused() const;
    BgNetState playbackNetState() const;
    std::uint8_t playbackBufferPercent() const;
    std::uint8_t playbackRetryCount() const;
    std::uint16_t playbackNetSpeedKBps() const;
    std::uint32_t cacheLimitMb() const;
    std::uint32_t cacheUsedMb() const;
    std::uint32_t cacheTrackCount() const;
    void cycleCacheLimitMb();
    void clearAudioCache();
    AudioBands playbackBands() const;
    void adjustMasterVolume(float delta);
    bool reconnectBgSysmodule();

    // Playback queue & transport
    void playQueue(const std::vector<Track>& tracks, int startIndex);
    void playQueueShuffled(const std::vector<Track>& tracks);
    void playTrackNow(const Track& track);
    void nextTrack();
    void prevTrack();
    void togglePause();
    void seekRelative(double deltaSec);
    void seekAbsolute(double targetSec);

    // Async content loading (never blocks 60fps UI)
    void refreshCurrentHomeViewAsync();
    void openCollectionAsync(const Playlist& collection);
    void searchAsync(SourceId source, const std::string& keyword);
    void rescanLocalLibraryAsync();

    // Multi-platform direct login & persistence
    void startNeteaseQrLoginAsync();
    void startQqQrLoginAsync();
    void startWechatQrLoginAsync();
    void cancelQrLogin();
    void pollActiveQrIfActive();
    void setNeteaseCookieAsync(const std::string& cookie);
    void setQqCookieAsync(const std::string& cookie);
    void logoutNetease();
    void logoutQq();
    void configureNavidrome(const NavidromeConfig& cfg);
    void logoutNavidrome();

    // Thread-safe snapshots for UI views
    std::optional<Track> currentTrack() const;
    std::vector<Track> queueSnapshot() const;
    int queueIndex() const;
    LyricDocument currentLyricsSnapshot() const;
    StreamInfo currentStreamSnapshot() const;
    std::vector<Playlist> homeCardsSnapshot() const;
    std::optional<Playlist> openedCollectionSnapshot() const;
    std::vector<Track> detailTracksSnapshot() const;
    std::string detailTitleSnapshot() const;
    bool isLoadingHome() const;
    bool isLoadingDetail() const;
    std::string statusBannerSnapshot() const;
    QrLoginSession qrSessionSnapshot() const;
    AccountProfile activeOnlineAccount() const;
    AccountProfile neteaseAccount() const;
    AccountProfile qqAccount() const;
    AccountProfile navidromeAccount() const;
    NavidromeConfig navidromeConfig() const;

    const ThemePalette& blendedPalette() const { return currentPalette_; }
    int coverTextureHandle() const { return coverNvgHandle_; }
    int qrTextureHandle() const { return qrNvgHandle_; }

    // Compact 64x64 soft-focus RGBA copy of current album cover for Fluid / Monet / Nomand GL shaders (UI thread)
    std::uint64_t coverSoftRevision() const { return coverSoftRev_; }
    const std::vector<std::uint8_t>& coverSoftRgba64() const { return coverSoftRgba64_; }

    AudioEngine& audio() { return audio_; }
    const AudioEngine& audio() const { return audio_; }

private:
    void startPlaybackWorker(
        Track track,
        std::uint64_t playGen,
        double startPosSec = 0.0,
        bool isRecovery = false,
        bool urlExpired = false);
    void recoverForegroundTrackAt(double resumePosSec, bool urlExpired, bool manualTrigger);
    void ensureLocalCacheInitialized();
    void fetchCoverAndLyricsWorker(Track track, std::uint64_t playGen);
    void pollBgServiceOnUi(float dtSec);
    void importBgQueueSnapshot();
    bool pushForegroundQueueToBg(double startPosSec, bool autoPlay);
    void saveVault();
    void loadVault();

    std::shared_ptr<IHttpClient> http_;
    std::shared_ptr<AmllLyricProvider> amll_;
    std::shared_ptr<LocalMusicSource> localSource_;
    std::shared_ptr<NeteaseDirectSource> neteaseSource_;
    std::shared_ptr<QqDirectSource> qqSource_;
    std::shared_ptr<NavidromeDirectSource> navidromeSource_;
    OmniSourceRegistry registry_;
    AudioEngine audio_;
    AudioCacheManager localCache_;
    std::atomic<bool> localCacheInited_{false};
    std::atomic<bool> pendingBgVaultReload_{false};
    BgIpcClient bgClient_;
    bool bgConnected_ = false;
    BgStatus bgStatus_{};
    double bgSmoothPosSec_ = 0.0;
    std::uint32_t lastSyncedBgRev_ = 0;
    std::string lastSyncedBgTrackId_;
    float bgPollTimer_ = 0.0f;
    float bgSeekHoldTimer_ = 0.0f;
    float sessionKeepAliveTimer_ = 0.0f;
    // 60fps interpolated drum/beat & phase-locked BPM envelopes fed by folia-sys IPC v5 telemetry
    float bgKickEnv_ = 0.0f;
    float bgSnareEnv_ = 0.0f;
    float bgHihatEnv_ = 0.0f;
    float bgBeatEnv_ = 0.0f;
    float bgDownbeatEnv_ = 0.0f;
    float bgBeatPhase_ = 0.0f;
    float bgEstimatedBpm_ = 120.0f;
    float bgSinceBeatSec_ = 0.0f;
    std::uint8_t bgBarBeatIdx_ = 0;
    std::uint32_t bgLastBeatCount_ = 0;
    std::uint32_t cacheLimitMb_ = 512;
    int fgRecoverAttempts_ = 0;
    double fgLastResumePosSec_ = 0.0;

    // UI state (main thread)
    AppSurface surface_ = AppSurface::Home;
    HomeGroup homeGroup_ = HomeGroup::Online;
    SourceId activeOnlineSource_ = SourceId::Netease;
    OnlineSubTab onlineSubTab_ = OnlineSubTab::Playlists;
    bool gridMapOpen_ = false;
    bool collectionDetailOpen_ = false;

    bool panelOpen_ = false;
    PanelTab panelTab_ = PanelTab::Cover;
    VisualizerStyle visualizerStyle_ = VisualizerStyle::Classic;
    BackgroundStyle backgroundStyle_ = BackgroundStyle::Fluid;
    NomandEffect nomandEffect_ = NomandEffect::FlutedGlass;
    bool daylightMode_ = false;
    bool uiSoundEnabled_ = true;
    bool screenOffMode_ = false;
    AudioQuality preferredQuality_ = AudioQuality::ExHigh;
    LoopMode loopMode_ = LoopMode::All;
    int lyricOffsetMs_ = 0;

    ThemePalette currentPalette_;
    ThemePalette targetPalette_;
    int coverNvgHandle_ = 0;
    int qrNvgHandle_ = 0;
    std::uint64_t coverSoftRev_ = 0;
    std::vector<std::uint8_t> coverSoftRgba64_; // 64x64x4 RGBA for GL cover-based background shaders
    std::uint64_t customBgRev_ = 0;
    int customBgW_ = 0;
    int customBgH_ = 0;
    std::vector<std::uint8_t> customBgRgba_;    // <=640px custom SD/URL wallpaper RGBA for 6th BG engine
    std::string customBgSource_;
    std::string customBgLoadedLabel_;
    std::optional<DecodedCoverPixels> pendingCustomBg_;
    std::uint64_t uploadedQrGen_ = 0;
    float qrPollTimer_ = 0.0f;

    // UI-thread LRU cover thumbnail cache (max 48 handles @ <=256px)
    std::unordered_map<std::string, int> coverCache_;
    std::deque<std::string> coverCacheOrder_;
    std::unordered_set<std::string> coverRequested_;

    // Synchronized data shared with background workers
    mutable std::mutex stateMutex_;
    mutable std::mutex vaultMutex_;
    std::vector<Track> queue_;
    int queueIndex_ = -1;
    LyricDocument currentLyrics_;
    StreamInfo currentStream_;

    std::vector<Playlist> homeCards_;
    std::optional<Playlist> openedCollection_;
    std::vector<Track> detailTracks_;
    std::string detailTitle_;
    bool loadingHome_ = false;
    bool loadingDetail_ = false;
    std::string statusBanner_;

    QrLoginSession qrSession_;
    bool qrPollingActive_ = false;
    bool qrPollInFlight_ = false;
    std::uint64_t qrTextureGen_ = 0;
    std::uint64_t qrSessionGen_ = 0;

    std::optional<DecodedCoverPixels> pendingCover_;
    std::deque<DecodedCoverPixels> pendingThumbCovers_;
    std::atomic<std::uint64_t> playGeneration_{0};
    std::atomic<std::uint64_t> homeGeneration_{0};
    std::atomic<std::uint64_t> detailGeneration_{0};

    BackgroundWorker ioWorker_;
    BackgroundWorker playWorker_;
    BackgroundWorker coverWorker_;
};

} // namespace folia::app
