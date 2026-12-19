#pragma once

#include "folia/app/ui_sfx.hpp"
#include "folia/audio_cache.hpp"
#include "folia/bg_ipc.hpp"
#include "folia/dsp_engine.hpp"
#include "folia/http_client.hpp"
#include "folia/types.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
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

namespace folia::app {

enum class PlaybackState {
    Idle,
    Loading,
    Playing,
    Paused,
    Ended,
    Error,
};

struct StreamCacheOptions {
    AudioCacheManager* cache = nullptr;
    std::string cacheKey;
    bool isCachedLocal = false;
};

// Native Switch audio engine: FFmpeg 7.1 streaming decode + real-time DSP/FFT + libnx audren 48kHz output
class AudioEngine {
public:
    explicit AudioEngine(std::shared_ptr<IHttpClient> http);
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init();
    void shutdown();

    // Opens a local path or HTTPS StreamInfo asynchronously with optional crossfade & start offset
    void playStream(
        const StreamInfo& stream,
        double knownDurationSec = 0.0,
        double startPosSec = 0.0,
        StreamCacheOptions cacheOpt = {});
    void stop();
    void setPaused(bool paused);
    void togglePause();
    void seekTo(double targetSec);
    void markError(const std::string& errMsg);
    void markErrorWithKind(const std::string& errMsg, BgErrorKind kind);

    void setDspParams(const DspParams& params);
    DspParams getDspParams() const;

    // Low-latency Switch UI interaction sound effects (mixed on dedicated audren Voice 1)
    void playUiSound(UiSound sound, float gain = 1.0f) { sfx_.trigger(sound, gain); }
    void setUiSoundEnabled(bool enabled) { sfx_.setEnabled(enabled); }
    bool isUiSoundEnabled() const { return sfx_.isEnabled(); }

    PlaybackState state() const { return state_.load(std::memory_order_acquire); }
    bool isPlaying() const { return state() == PlaybackState::Playing; }
    bool isPaused() const { return state() == PlaybackState::Paused; }
    BgNetState netState() const { return netState_.load(std::memory_order_acquire); }
    void setNetState(BgNetState st) { netState_.store(st, std::memory_order_release); }
    BgErrorKind errorKind() const { return errorKind_.load(std::memory_order_acquire); }
    void setErrorKind(BgErrorKind k) { errorKind_.store(k, std::memory_order_release); }
    std::uint8_t bufferPercent() const { return bufferPercent_.load(std::memory_order_acquire); }
    std::uint8_t retryCount() const { return retryCount_.load(std::memory_order_acquire); }
    std::uint16_t netSpeedKBps() const { return netSpeedKBps_.load(std::memory_order_acquire); }
    std::uint32_t healthyPlayMs() const { return healthyPlayMs_.load(std::memory_order_acquire); }
    double currentTimeSec() const;
    double durationSec() const { return durationSec_.load(std::memory_order_acquire); }
    std::string lastError() const;
    AudioBands latestBands() const { return dsp_.latestBands(); }

    void setOnTrackEnded(std::function<void()> cb);
    void setOnStreamNeedRecover(std::function<void(double resumePosSec, bool urlExpired)> cb);

private:
    void decodeThreadMain();
    void outputThreadMain();

    std::shared_ptr<IHttpClient> http_;
    StereoRingBuffer ring_{98304}; // ~2.0 seconds stereo float32 buffer @ 48kHz
    AudioDspEngine dsp_;
    UiSfxMixer sfx_;

    std::atomic<bool> initialized_{false};
    std::atomic<bool> quitting_{false};
    std::atomic<PlaybackState> state_{PlaybackState::Idle};
    std::atomic<BgNetState> netState_{BgNetState::Idle};
    std::atomic<BgErrorKind> errorKind_{BgErrorKind::None};
    std::atomic<std::uint8_t> bufferPercent_{0};
    std::atomic<std::uint8_t> retryCount_{0};
    std::atomic<std::uint16_t> netSpeedKBps_{0};
    std::atomic<std::uint32_t> healthyPlayMs_{0};
    std::atomic<bool> paused_{false};
    std::atomic<double> durationSec_{0.0};
    std::atomic<std::uint64_t> playedFrames_{0};
    std::atomic<double> baseClockSec_{0.0};

    // Pending commands from UI thread to decode thread
    mutable std::mutex cmdMutex_;
    std::condition_variable cmdCv_;
    StreamInfo pendingStream_;
    double pendingDuration_ = 0.0;
    double pendingStartPos_ = 0.0;
    StreamCacheOptions pendingCacheOpt_{};
    bool hasPendingOpen_ = false;
    bool hasPendingStop_ = false;
    bool hasPendingSeek_ = false;
    double pendingSeekSec_ = 0.0;
    std::atomic<std::uint64_t> generation_{0};

    // Crossfade tail snapshot captured when switching songs smoothly
    std::mutex fadeMutex_;
    std::vector<float> fadeOutTail_;
    std::size_t fadeOutPos_ = 0;

    mutable std::mutex errMutex_;
    std::string lastError_;

    std::mutex cbMutex_;
    std::function<void()> onTrackEnded_;
    std::function<void(double resumePosSec, bool urlExpired)> onStreamNeedRecover_;

#if defined(__SWITCH__)
    static void* decodeThreadEntry(void* arg);
    static void* outputThreadEntry(void* arg);
    pthread_t decodeThread_{};
    pthread_t outputThread_{};
    bool decodeStarted_ = false;
    bool outputStarted_ = false;
#else
    std::thread decodeThread_;
    std::thread outputThread_;
#endif
};

} // namespace folia::app
