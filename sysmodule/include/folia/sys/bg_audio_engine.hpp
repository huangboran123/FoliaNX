#pragma once

#include "folia/audio_cache.hpp"
#include "folia/bg_ipc.hpp"
#include "folia/sys/switch_native_http.hpp"
#include "folia/types.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#if defined(__SWITCH__)
#include <pthread.h>
#else
#include <thread>
#endif

namespace folia::sys {

struct BgStreamCacheOptions {
    AudioCacheManager* cache = nullptr; // Non-owning; records sequential 0->EOF stream into disk cache when non-null
    std::string cacheKey;
    bool isCachedLocal = false;         // True when stream.url points to an already-cached local .dat file
};

// Ultra-lightweight multi-format background audio engine for Atmosphère sysmodules.
// Zero FFmpeg dependency: decodes MP3 (dr_mp3), FLAC (dr_flac), WAV (dr_wav), and OGG
// (stb_vorbis) from either local SD files or HTTP/HTTPS Range streams, resamples to 48kHz
// stereo, outputs directly to Horizon OS `audout`, and balances running game volume via `aud:a`.
class BgAudioEngine {
public:
    static constexpr int kOutSampleRate = 48000;
    static constexpr int kOutChannels = 2;

    explicit BgAudioEngine(std::shared_ptr<SwitchNativeHttpClient> http);
    ~BgAudioEngine();

    BgAudioEngine(const BgAudioEngine&) = delete;
    BgAudioEngine& operator=(const BgAudioEngine&) = delete;

    bool init();
    void shutdown();

    void playStream(
        const StreamInfo& stream,
        double knownDurationSec = 0.0,
        double startPosSec = 0.0,
        BgStreamCacheOptions cacheOpt = {});
    void stop();
    void setPaused(bool paused);
    void togglePause();
    void seekTo(double targetSec);
    void markError(const std::string& errMsg);
    void markErrorWithKind(const std::string& errMsg, BgErrorKind kind);

    void setMusicVolume(float vol);
    float musicVolume() const { return musicVolume_.load(std::memory_order_acquire); }

    void setGameVolume(float vol);
    float gameVolume() const { return gameVolume_.load(std::memory_order_acquire); }
    bool isGameAudioAvailable() const { return gameAudioAvailable_.load(std::memory_order_acquire); }
    // Polls pmdmnt / aud:a on a low-priority worker thread (never inside real-time audio output loop!)
    void pollGameVolume(bool force);

    BgPlayState state() const { return state_.load(std::memory_order_acquire); }
    BgNetState netState() const { return netState_.load(std::memory_order_acquire); }
    void setNetState(BgNetState st) {
        netState_.store(st, std::memory_order_release);
        if (st == BgNetState::StreamError || st == BgNetState::NetError) {
            const BgErrorKind cur = errorKind_.load(std::memory_order_acquire);
            if (cur == BgErrorKind::None) {
                errorKind_.store(st == BgNetState::NetError ? BgErrorKind::Network : BgErrorKind::Unknown,
                                 std::memory_order_release);
            }
        } else {
            errorKind_.store(BgErrorKind::None, std::memory_order_release);
        }
    }
    BgErrorKind errorKind() const { return errorKind_.load(std::memory_order_acquire); }
    void setErrorKind(BgErrorKind k) { errorKind_.store(k, std::memory_order_release); }
    std::uint8_t bufferPercent() const { return bufferPercent_.load(std::memory_order_acquire); }
    std::uint8_t retryCount() const { return retryCount_.load(std::memory_order_acquire); }
    std::uint16_t netSpeedKBps() const { return netSpeedKBps_.load(std::memory_order_acquire); }
    std::uint32_t healthyPlayMs() const { return healthyPlayMs_.load(std::memory_order_acquire); }
    double currentTimeSec() const { return positionSec_.load(std::memory_order_acquire); }
    double durationSec() const { return durationSec_.load(std::memory_order_acquire); }
    std::string lastError() const;

    AudioBands latestBands() const;
    void setOnTrackEnded(std::function<void()> cb);
    void setOnStreamNeedRecover(std::function<void(double resumePosSec, bool urlExpired)> cb);

private:
#if defined(__SWITCH__)
    static void* playbackThreadEntry(void* arg);
#endif
    void playbackThreadMain();

    std::shared_ptr<SwitchNativeHttpClient> http_;

    std::atomic<bool> initialized_{false};
    std::atomic<bool> quitting_{false};
    std::atomic<bool> paused_{false};
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<BgPlayState> state_{BgPlayState::Idle};
    std::atomic<BgNetState> netState_{BgNetState::Idle};
    std::atomic<BgErrorKind> errorKind_{BgErrorKind::None};
    std::atomic<std::uint8_t> bufferPercent_{0};
    std::atomic<std::uint8_t> retryCount_{0};
    std::atomic<std::uint16_t> netSpeedKBps_{0};
    std::atomic<std::uint32_t> healthyPlayMs_{0};

    std::atomic<double> positionSec_{0.0};
    std::atomic<double> durationSec_{0.0};
    std::atomic<float> musicVolume_{0.85f};
    std::atomic<float> gameVolume_{1.0f};
    std::atomic<bool> gameVolDirty_{true};
    std::atomic<bool> gameAudioAvailable_{false};

    mutable std::mutex cmdMutex_;
    std::condition_variable cmdCv_;
    StreamInfo pendingStream_;
    double pendingDuration_ = 0.0;
    double pendingStartPos_ = 0.0;
    BgStreamCacheOptions pendingCacheOpt_{};
    bool hasPendingOpen_ = false;
    bool hasPendingStop_ = false;
    bool hasPendingSeek_ = false;
    double pendingSeekSec_ = 0.0;

    mutable std::mutex errMutex_;
    std::string lastError_;

    mutable std::mutex bandsMutex_;
    AudioBands bands_{};

    std::mutex cbMutex_;
    std::function<void()> onTrackEnded_;
    std::function<void(double resumePosSec, bool urlExpired)> onStreamNeedRecover_;

    std::uint64_t lastGamePid_ = 0;

#if defined(__SWITCH__)
    pthread_t playThread_{};
    bool playStarted_ = false;
#else
    std::thread playThread_;
#endif
};

} // namespace folia::sys
