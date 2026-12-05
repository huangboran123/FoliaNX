#pragma once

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

    void playStream(const StreamInfo& stream, double knownDurationSec = 0.0, double startPosSec = 0.0);
    void stop();
    void setPaused(bool paused);
    void togglePause();
    void seekTo(double targetSec);

    void setMusicVolume(float vol);
    float musicVolume() const { return musicVolume_.load(std::memory_order_acquire); }

    void setGameVolume(float vol);
    float gameVolume() const { return gameVolume_.load(std::memory_order_acquire); }
    bool isGameAudioAvailable() const { return gameAudioAvailable_.load(std::memory_order_acquire); }
    // Polls pmdmnt / aud:a on a low-priority worker thread (never inside real-time audio output loop!)
    void pollGameVolume(bool force);

    BgPlayState state() const { return state_.load(std::memory_order_acquire); }
    double currentTimeSec() const { return positionSec_.load(std::memory_order_acquire); }
    double durationSec() const { return durationSec_.load(std::memory_order_acquire); }
    std::string lastError() const;

    AudioBands latestBands() const;
    void setOnTrackEnded(std::function<void()> cb);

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

    std::uint64_t lastGamePid_ = 0;

#if defined(__SWITCH__)
    pthread_t playThread_{};
    bool playStarted_ = false;
#else
    std::thread playThread_;
#endif
};

} // namespace folia::sys
