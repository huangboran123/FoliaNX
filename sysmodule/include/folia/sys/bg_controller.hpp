#pragma once

#include "folia/amll_lyrics.hpp"
#include "folia/audio_cache.hpp"
#include "folia/bg_ipc.hpp"
#include "folia/local_source.hpp"
#include "folia/music_source.hpp"
#include "folia/navidrome_source.hpp"
#include "folia/netease_source.hpp"
#include "folia/qq_source.hpp"
#include "folia/sys/bg_audio_engine.hpp"
#include "folia/sys/switch_native_http.hpp"
#include "folia/types.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if defined(__SWITCH__)
#include <pthread.h>
#else
#include <thread>
#endif

namespace folia::sys {

// Background service controller inside folia-sys.
// Manages all 4 sources (Local + NetEase + QQ + Navidrome), vault credentials,
// background playback queue, lyric synchronization, and audout/aud:a audio output.
class BgServiceController {
public:
    BgServiceController();
    ~BgServiceController();

    BgServiceController(const BgServiceController&) = delete;
    BgServiceController& operator=(const BgServiceController&) = delete;

    bool init();
    void shutdown();

    void fillStatus(BgStatus& out) const;
    bool copyCoverArt(std::uint8_t* dstRgba, std::size_t dstSize, std::uint32_t& outRev) const;
    bool setQueueFromJson(
        std::string jsonUtf8,
        std::uint32_t startIndex,
        bool autoPlay,
        double startPositionSec = 0.0,
        std::uint32_t* outQueueRev = nullptr);
    std::string exportQueueJson() const;

    void playPause();
    void setPaused(bool paused);
    void stop();
    void nextTrack();
    void prevTrack();
    void playIndex(std::uint32_t index);
    void seekSeconds(double targetSec);

    void setMusicVolume(float vol);
    void setGameVolume(float vol);
    void setLoopMode(BgLoopMode mode);
    void setLyricPosition(BgLyricPosition pos);
    void setAudioQuality(AudioQuality q);
    void setLyricOffsetMs(std::int32_t offsetMs);
    void setCacheLimitMb(std::uint32_t limitMb);
    void clearAudioCache();

    void reloadVaultAsync();
    void loadLocalLibraryAndPlayAsync();

private:
#if defined(__SWITCH__)
    static void* workerEntry(void* arg);
#endif
    void workerLoop();
    void postWork(std::function<void()> task, bool clearPending = false);

    void loadVaultLockedOrAsync();
    void saveRefreshedCookiesToVault();
    void loadBgState();
    void saveBgState();
    void resolveAndStartTrack(
        const Track& track,
        std::uint64_t gen,
        double startPosSec = 0.0,
        bool isRecovery = false,
        bool urlExpired = false);
    void recoverCurrentTrackAt(double resumePosSec, bool urlExpired, bool manualTrigger);
    void fetchCoverAndExtractColor(const Track& track, std::uint64_t gen);

    std::shared_ptr<SwitchNativeHttpClient> http_;
    std::shared_ptr<AmllLyricProvider> amll_;
    std::shared_ptr<LocalMusicSource> localSource_;
    std::shared_ptr<NeteaseDirectSource> neteaseSource_;
    std::shared_ptr<QqDirectSource> qqSource_;
    std::shared_ptr<NavidromeDirectSource> navidromeSource_;
    OmniSourceRegistry registry_;
    AudioCacheManager cache_;
    BgAudioEngine audio_;

    mutable std::mutex stateMutex_;
    std::vector<Track> queue_;
    int queueIndex_ = -1;
    std::uint32_t queueRevision_ = 1;
    StreamInfo currentStream_;
    std::string statusMessage_ = "就绪 · 可在前台点歌或载入本地曲库";

    std::uint32_t coverRevision_ = 0;
    bool hasCoverArt_ = false;
    std::uint8_t accentR_ = 0;
    std::uint8_t accentG_ = 0;
    std::uint8_t accentB_ = 0;
    std::uint8_t accentSubR_ = 0;
    std::uint8_t accentSubG_ = 0;
    std::uint8_t accentSubB_ = 0;
    std::vector<std::uint8_t> coverRgba_;

    BgLoopMode loopMode_ = BgLoopMode::All;
    AudioQuality preferredQuality_ = AudioQuality::ExHigh;
    std::int32_t lyricOffsetMs_ = 0;
    int recoverAttempts_ = 0;
    double lastResumePosSec_ = 0.0;
    std::atomic<std::uint32_t> desiredCacheLimitMb_{512};
    std::atomic<bool> gameVolWake_{true};
    std::atomic<bool> stateSaveDirty_{false};
    std::atomic<bool> vaultCookieSaveDirty_{false};

    std::atomic<std::uint64_t> playGen_{0};
    std::atomic<bool> stopping_{false};

    std::mutex workerMutex_;
    std::condition_variable workerCv_;
    std::deque<std::function<void()>> workerQueue_;
#if defined(__SWITCH__)
    pthread_t workerThread_{};
    bool workerStarted_ = false;
#else
    std::thread workerThread_;
    bool workerStarted_ = false;
#endif
};

} // namespace folia::sys
