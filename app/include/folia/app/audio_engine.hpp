#pragma once

#include "folia/app/ui_sfx.hpp"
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

// Native Switch audio engine: FFmpeg 7.1 streaming decode + real-time DSP/FFT + libnx audren 48kHz output
class AudioEngine {
public:
    explicit AudioEngine(std::shared_ptr<IHttpClient> http);
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init();
    void shutdown();

    // Opens a local path or HTTPS StreamInfo asynchronously with optional crossfade from previous track
    void playStream(const StreamInfo& stream, double knownDurationSec = 0.0);
    void stop();
    void setPaused(bool paused);
    void togglePause();
    void seekTo(double targetSec);

    void setDspParams(const DspParams& params);
    DspParams getDspParams() const;

    // Low-latency Switch UI interaction sound effects (mixed on dedicated audren Voice 1)
    void playUiSound(UiSound sound, float gain = 1.0f) { sfx_.trigger(sound, gain); }
    void setUiSoundEnabled(bool enabled) { sfx_.setEnabled(enabled); }
    bool isUiSoundEnabled() const { return sfx_.isEnabled(); }

    PlaybackState state() const { return state_.load(std::memory_order_acquire); }
    bool isPlaying() const { return state() == PlaybackState::Playing; }
    bool isPaused() const { return state() == PlaybackState::Paused; }
    double currentTimeSec() const;
    double durationSec() const { return durationSec_.load(std::memory_order_acquire); }
    std::string lastError() const;
    AudioBands latestBands() const { return dsp_.latestBands(); }

    void setOnTrackEnded(std::function<void()> cb);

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
    std::atomic<bool> paused_{false};
    std::atomic<double> durationSec_{0.0};
    std::atomic<std::uint64_t> playedFrames_{0};
    std::atomic<double> baseClockSec_{0.0};

    // Pending commands from UI thread to decode thread
    mutable std::mutex cmdMutex_;
    std::condition_variable cmdCv_;
    StreamInfo pendingStream_;
    double pendingDuration_ = 0.0;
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
