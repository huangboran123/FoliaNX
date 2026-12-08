#include "folia/app/audio_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#if defined(FOLIANX_HAS_FFMPEG)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#endif

#if defined(__SWITCH__)
#include <malloc.h>
#include <switch.h>
#endif

namespace folia::app {
namespace {

constexpr int kOutSampleRate = AudioDspEngine::kSampleRate;
constexpr int kWaveBufCount = 4;
constexpr std::size_t kFramesPerBuf = 1024; // ~21.3 ms per wave buffer @ 48 kHz
constexpr std::size_t kBytesPerBuf = kFramesPerBuf * 2 * sizeof(std::int16_t);
constexpr int kSfxWaveBufCount = 4;
constexpr std::size_t kSfxFramesPerBuf = 512; // ~10.67 ms ultra-low latency UI SFX buffer @ 48 kHz
constexpr std::size_t kSfxBytesPerBuf = kSfxFramesPerBuf * 2 * sizeof(std::int16_t);

#if defined(FOLIANX_HAS_FFMPEG)
// Custom HTTP Range prefetch AVIO reader so Switch streams HTTPS music directly via libcurl
// with automatic retry, expired-URL (401/403/410) detection, speed telemetry, and disk caching.
struct HttpRangeAvio {
    std::shared_ptr<IHttpClient> http;
    StreamInfo stream;
    StreamCacheOptions cacheOpt;
    std::atomic<std::uint64_t>* generation = nullptr;
    std::uint64_t myGen = 0;
    std::atomic<bool>* quitting = nullptr;
    std::atomic<BgNetState>* netState = nullptr;
    std::atomic<std::uint8_t>* retryCount = nullptr;
    std::atomic<std::uint16_t>* netSpeedKBps = nullptr;

    std::int64_t totalSize = -1;
    std::int64_t readPos = 0;
    std::int64_t cacheStart = 0;
    std::vector<std::uint8_t> cache;
    bool ioError = false;
    bool urlExpired = false;
    bool reachedEof = false;
    StereoRingBuffer* ring = nullptr;
    static constexpr std::size_t kChunkBytes = 512 * 1024;

    // Optional sequential disk cache recorder (0 -> EOF)
    std::FILE* cacheFp = nullptr;
    std::string cachePartPath;
    std::int64_t cacheWritten = 0;
    bool cacheDisabled = false;
    bool cacheCommitted = false;

    ~HttpRangeAvio() {
        if (!cacheCommitted) abortCacheRecording();
    }

    void abortCacheRecording() {
        if (cacheFp) {
            std::fclose(cacheFp);
            cacheFp = nullptr;
        }
        if (!cachePartPath.empty() && cacheOpt.cache) {
            cacheOpt.cache->abortPartFile(cachePartPath);
        }
        cachePartPath.clear();
        cacheWritten = 0;
        cacheDisabled = true;
    }

    void recordSequentialChunk(std::int64_t offset, const std::uint8_t* data, std::size_t sz) {
        if (cacheDisabled || cacheCommitted || !cacheOpt.cache || cacheOpt.cacheKey.empty() || cacheOpt.cache->limitMb() == 0) {
            return;
        }
        if (offset == 0 && !cacheFp) {
            cachePartPath = cacheOpt.cache->beginPartPath(cacheOpt.cacheKey);
            if (cachePartPath.empty()) {
                cacheDisabled = true;
                return;
            }
            cacheFp = std::fopen(cachePartPath.c_str(), "wb");
            if (!cacheFp) {
                cacheDisabled = true;
                cachePartPath.clear();
                return;
            }
            cacheWritten = 0;
        }
        if (!cacheFp) {
            if (offset > 0) cacheDisabled = true;
            return;
        }
        if (offset < cacheWritten) {
            // Overlap or re-read inside already-written prefix
            const std::int64_t endOff = offset + static_cast<std::int64_t>(sz);
            if (endOff <= cacheWritten) return;
            const std::size_t skip = static_cast<std::size_t>(cacheWritten - offset);
            data += skip;
            sz -= skip;
            offset = cacheWritten;
        }
        if (offset != cacheWritten) {
            abortCacheRecording();
            return;
        }
        if (sz > 0) {
            if (std::fwrite(data, 1, sz, cacheFp) != sz) {
                abortCacheRecording();
                return;
            }
            cacheWritten += static_cast<std::int64_t>(sz);
        }
        if (totalSize > 0 && cacheWritten == totalSize) {
            std::fflush(cacheFp);
            std::fclose(cacheFp);
            cacheFp = nullptr;
            if (cacheOpt.cache->commitPartFile(cacheOpt.cacheKey, cachePartPath, static_cast<std::uint64_t>(cacheWritten))) {
                cacheCommitted = true;
            }
            cachePartPath.clear();
        }
    }

    bool isAborted() const {
        return (quitting && quitting->load(std::memory_order_acquire)) ||
               (generation && generation->load(std::memory_order_acquire) != myGen);
    }

    bool fetchChunkAt(std::int64_t offset) {
        if (!http || isAborted()) return false;
        ioError = false;
        urlExpired = false;
        reachedEof = false;

        const bool ringHealthy = (ring && ring->availableReadFrames() >= 19200); // >= 400ms audio buffered
        constexpr int kMaxAttempts = 4;
        int authFailCount = 0;
        for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
            if (isAborted()) return false;
            if (netState) {
                if (attempt > 0 && (!ringHealthy || attempt >= 2)) {
                    netState->store(BgNetState::Reconnecting, std::memory_order_release);
                } else if (offset == 0 && !ringHealthy) {
                    netState->store(BgNetState::Connecting, std::memory_order_release);
                } else if (!ringHealthy) {
                    netState->store(BgNetState::Buffering, std::memory_order_release);
                }
            }
            if (retryCount) {
                retryCount->store(static_cast<std::uint8_t>(attempt), std::memory_order_release);
            }

            HttpRequest req;
            req.method = "GET";
            req.url = stream.url;
            req.timeoutMs = 15000;
            for (const auto& [k, v] : stream.headers) req.headers[k] = v;

            std::int64_t endByte = offset + static_cast<std::int64_t>(kChunkBytes) - 1;
            if (totalSize > 0 && endByte >= totalSize) endByte = totalSize - 1;
            if (totalSize > 0 && offset >= totalSize) {
                reachedEof = true;
                return false;
            }
            req.headers["Range"] = "bytes=" + std::to_string(offset) + "-" + std::to_string(endByte);

            const auto t0 = std::chrono::steady_clock::now();
            auto resp = http->send(req);
            if (isAborted()) return false;

            if (resp.statusCode == 416 && offset > 0) {
                // Clean EOF at Range boundary
                if (totalSize < 0) totalSize = offset;
                reachedEof = true;
                return false;
            }

            if (resp.statusCode == 401 || resp.statusCode == 403 || resp.statusCode == 410) {
                ++authFailCount;
                // Retry once on transient CDN 403 rate-limit before declaring URL expired
                if (resp.statusCode == 403 && authFailCount == 1 && attempt + 1 < kMaxAttempts) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    continue;
                }
                urlExpired = true;
                ioError = true;
                if (netSpeedKBps) netSpeedKBps->store(0, std::memory_order_release);
                if (netState) netState->store(BgNetState::NetError, std::memory_order_release);
                return false;
            }

            // CRITICAL: strictly require resp.error.empty() so truncated/timed-out chunks are NEVER fed to FFmpeg!
            if (resp.error.empty() && (resp.statusCode == 206 || resp.statusCode == 200) && !resp.body.empty()) {
                const auto elapsedMs = std::max<std::int64_t>(
                    1, std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t0).count());
                if (netSpeedKBps) {
                    const double kbps = (static_cast<double>(resp.body.size()) / 1024.0) /
                                        (static_cast<double>(elapsedMs) / 1000.0);
                    netSpeedKBps->store(static_cast<std::uint16_t>(std::clamp(kbps, 0.0, 65535.0)),
                                        std::memory_order_release);
                }
                if (retryCount) retryCount->store(0, std::memory_order_release);

                auto cr = resp.headers.find("content-range");
                if (cr != resp.headers.end()) {
                    auto slash = cr->second.find('/');
                    if (slash != std::string::npos) {
                        std::int64_t parsed = std::strtoll(cr->second.c_str() + slash + 1, nullptr, 10);
                        if (parsed > 0) totalSize = parsed;
                    }
                } else if (resp.statusCode == 200) {
                    totalSize = static_cast<std::int64_t>(resp.body.size());
                    cacheStart = 0;
                    cache.assign(resp.body.begin(), resp.body.end());
                    recordSequentialChunk(0, cache.data(), cache.size());
                    if (netState) netState->store(BgNetState::Streaming, std::memory_order_release);
                    if (offset >= totalSize) {
                        reachedEof = true;
                        return false;
                    }
                    return !cache.empty();
                }

                cacheStart = offset;
                cache.assign(resp.body.begin(), resp.body.end());
                recordSequentialChunk(offset, cache.data(), cache.size());
                if (netState) netState->store(BgNetState::Streaming, std::memory_order_release);
                return !cache.empty();
            }

            if (netSpeedKBps) netSpeedKBps->store(0, std::memory_order_release);
            if (attempt + 1 < kMaxAttempts) {
                for (int s = 0; s < (attempt + 1) * 3; ++s) {
                    if (isAborted()) return false;
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
        }

        ioError = true;
        if (netState) netState->store(BgNetState::NetError, std::memory_order_release);
        return false;
    }

    static int interruptCb(void* opaque) {
        auto* self = static_cast<HttpRangeAvio*>(opaque);
        return (self && self->isAborted()) ? 1 : 0;
    }

    static int readPacket(void* opaque, std::uint8_t* buf, int bufSize) {
        auto* self = static_cast<HttpRangeAvio*>(opaque);
        if (!self || self->isAborted()) return AVERROR_EXIT;
        if (self->totalSize > 0 && self->readPos >= self->totalSize) return AVERROR_EOF;

        const bool inCache = !self->cache.empty() &&
            self->readPos >= self->cacheStart &&
            self->readPos < self->cacheStart + static_cast<std::int64_t>(self->cache.size());
        if (!inCache) {
            if (!self->fetchChunkAt(self->readPos)) {
                if (self->reachedEof) return AVERROR_EOF;
                return self->isAborted() ? AVERROR_EXIT : AVERROR(EIO);
            }
        }

        const std::size_t offInCache = static_cast<std::size_t>(self->readPos - self->cacheStart);
        const std::size_t avail = self->cache.size() - offInCache;
        const std::size_t toCopy = std::min<std::size_t>(avail, static_cast<std::size_t>(bufSize));
        if (toCopy == 0) return AVERROR_EOF;

        std::memcpy(buf, self->cache.data() + offInCache, toCopy);
        self->readPos += static_cast<std::int64_t>(toCopy);
        return static_cast<int>(toCopy);
    }

    static std::int64_t seekPacket(void* opaque, std::int64_t offset, int whence) {
        auto* self = static_cast<HttpRangeAvio*>(opaque);
        if (!self) return AVERROR(EINVAL);
        if (whence == AVSEEK_SIZE) return self->totalSize;

        std::int64_t nextPos = self->readPos;
        if (whence == SEEK_SET) nextPos = offset;
        else if (whence == SEEK_CUR) nextPos = self->readPos + offset;
        else if (whence == SEEK_END) {
            if (self->totalSize < 0) return AVERROR(EINVAL);
            nextPos = self->totalSize + offset;
        } else {
            return AVERROR(EINVAL);
        }

        if (nextPos < 0) nextPos = 0;
        if (self->totalSize > 0 && nextPos > self->totalSize) nextPos = self->totalSize;
        self->readPos = nextPos;
        return self->readPos;
    }
};
#endif

} // namespace

AudioEngine::AudioEngine(std::shared_ptr<IHttpClient> http)
    : http_(std::move(http)) {}

AudioEngine::~AudioEngine() {
    shutdown();
}

#if defined(__SWITCH__)
void* AudioEngine::decodeThreadEntry(void* arg) {
    static_cast<AudioEngine*>(arg)->decodeThreadMain();
    return nullptr;
}

void* AudioEngine::outputThreadEntry(void* arg) {
    static_cast<AudioEngine*>(arg)->outputThreadMain();
    return nullptr;
}
#endif

bool AudioEngine::init() {
    if (initialized_.exchange(true)) return true;
    quitting_.store(false, std::memory_order_release);
#if defined(__SWITCH__)
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    decodeStarted_ = (pthread_create(&decodeThread_, &attr, &AudioEngine::decodeThreadEntry, this) == 0);
    outputStarted_ = (pthread_create(&outputThread_, &attr, &AudioEngine::outputThreadEntry, this) == 0);
    pthread_attr_destroy(&attr);
    return decodeStarted_ && outputStarted_;
#else
    decodeThread_ = std::thread(&AudioEngine::decodeThreadMain, this);
    outputThread_ = std::thread(&AudioEngine::outputThreadMain, this);
    return true;
#endif
}

void AudioEngine::shutdown() {
    if (!initialized_.exchange(false)) return;
    quitting_.store(true, std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_acq_rel);
    cmdCv_.notify_all();
#if defined(__SWITCH__)
    if (decodeStarted_) {
        pthread_join(decodeThread_, nullptr);
        decodeStarted_ = false;
    }
    if (outputStarted_) {
        pthread_join(outputThread_, nullptr);
        outputStarted_ = false;
    }
#else
    if (decodeThread_.joinable()) decodeThread_.join();
    if (outputThread_.joinable()) outputThread_.join();
#endif
}

void AudioEngine::playStream(
    const StreamInfo& stream,
    double knownDurationSec,
    double startPosSec,
    StreamCacheOptions cacheOpt) {
    // Capture short crossfade tail from currently buffered audio before clearing ring
    const float fadeSec = std::clamp(dsp_.getParams().crossfadeSec, 0.0f, 4.0f);
    if (fadeSec > 0.05f && state() == PlaybackState::Playing) {
        const std::size_t maxTailFrames = static_cast<std::size_t>(fadeSec * kOutSampleRate);
        const std::size_t avail = std::min(ring_.availableReadFrames(), maxTailFrames);
        if (avail > 512) {
            std::vector<float> tail(avail * 2);
            std::size_t got = ring_.readFrames(tail.data(), avail);
            tail.resize(got * 2);
            std::lock_guard<std::mutex> fl(fadeMutex_);
            fadeOutTail_ = std::move(tail);
            fadeOutPos_ = 0;
        }
    }

    const double clampedStart = std::max(0.0, startPosSec);
    generation_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        pendingStream_ = stream;
        pendingDuration_ = knownDurationSec;
        pendingStartPos_ = clampedStart;
        pendingCacheOpt_ = std::move(cacheOpt);
        hasPendingOpen_ = true;
        hasPendingStop_ = false;
        hasPendingSeek_ = false;
    }
    paused_.store(false, std::memory_order_release);
    baseClockSec_.store(clampedStart, std::memory_order_release);
    playedFrames_.store(0, std::memory_order_release);
    bufferPercent_.store(0, std::memory_order_release);
    retryCount_.store(0, std::memory_order_release);
    netSpeedKBps_.store(0, std::memory_order_release);
    healthyPlayMs_.store(0, std::memory_order_release);
    state_.store(PlaybackState::Loading, std::memory_order_release);
    cmdCv_.notify_all();
}

void AudioEngine::stop() {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        hasPendingStop_ = true;
        hasPendingOpen_ = false;
        hasPendingSeek_ = false;
    }
    ring_.clear();
    netState_.store(BgNetState::Idle, std::memory_order_release);
    bufferPercent_.store(0, std::memory_order_release);
    retryCount_.store(0, std::memory_order_release);
    netSpeedKBps_.store(0, std::memory_order_release);
    healthyPlayMs_.store(0, std::memory_order_release);
    state_.store(PlaybackState::Idle, std::memory_order_release);
    cmdCv_.notify_all();
}

void AudioEngine::markError(const std::string& errMsg) {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        hasPendingStop_ = true;
        hasPendingOpen_ = false;
        hasPendingSeek_ = false;
    }
    {
        std::lock_guard<std::mutex> el(errMutex_);
        lastError_ = errMsg;
    }
    ring_.clear();
    netState_.store(BgNetState::NetError, std::memory_order_release);
    netSpeedKBps_.store(0, std::memory_order_release);
    state_.store(PlaybackState::Error, std::memory_order_release);
    cmdCv_.notify_all();
}

void AudioEngine::setPaused(bool paused) {
    paused_.store(paused, std::memory_order_release);
    auto s = state();
    if (s == PlaybackState::Playing && paused) state_.store(PlaybackState::Paused, std::memory_order_release);
    else if (s == PlaybackState::Paused && !paused) state_.store(PlaybackState::Playing, std::memory_order_release);
}

void AudioEngine::togglePause() {
    setPaused(!paused_.load(std::memory_order_acquire));
}

void AudioEngine::seekTo(double targetSec) {
    double dur = durationSec_.load(std::memory_order_acquire);
    double clamped = std::max(0.0, dur > 0.0 ? std::min(targetSec, dur - 0.1) : targetSec);
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        hasPendingSeek_ = true;
        pendingSeekSec_ = clamped;
    }
    cmdCv_.notify_all();
}

void AudioEngine::setDspParams(const DspParams& params) {
    dsp_.setParams(params);
}

DspParams AudioEngine::getDspParams() const {
    return dsp_.getParams();
}

double AudioEngine::currentTimeSec() const {
    const double base = baseClockSec_.load(std::memory_order_acquire);
    const std::uint64_t frames = playedFrames_.load(std::memory_order_acquire);
    return base + static_cast<double>(frames) / static_cast<double>(kOutSampleRate);
}

std::string AudioEngine::lastError() const {
    std::lock_guard<std::mutex> lock(errMutex_);
    return lastError_;
}

void AudioEngine::setOnTrackEnded(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(cbMutex_);
    onTrackEnded_ = std::move(cb);
}

void AudioEngine::setOnStreamNeedRecover(std::function<void(double resumePosSec, bool urlExpired)> cb) {
    std::lock_guard<std::mutex> lock(cbMutex_);
    onStreamNeedRecover_ = std::move(cb);
}

void AudioEngine::decodeThreadMain() {
#if defined(FOLIANX_HAS_FFMPEG)
    AVFormatContext* fmtCtx = nullptr;
    AVIOContext* avioCtx = nullptr;
    std::unique_ptr<HttpRangeAvio> httpReader;
    AVCodecContext* codecCtx = nullptr;
    SwrContext* swrCtx = nullptr;
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    int audioStreamIdx = -1;
    std::uint64_t activeGen = 0;
    bool eofReached = false;

    auto closeDecoder = [&]() {
        if (swrCtx) { swr_free(&swrCtx); swrCtx = nullptr; }
        if (codecCtx) { avcodec_free_context(&codecCtx); codecCtx = nullptr; }
        if (fmtCtx) { avformat_close_input(&fmtCtx); fmtCtx = nullptr; }
        if (avioCtx) {
            av_freep(&avioCtx->buffer);
            avio_context_free(&avioCtx);
            avioCtx = nullptr;
        }
        httpReader.reset();
        audioStreamIdx = -1;
        eofReached = false;
    };

    auto openDecoder = [&](const StreamInfo& stream, double fallbackDur, double startPosSec,
                           const StreamCacheOptions& cacheOpt, bool& urlExpiredOut) -> bool {
        closeDecoder();
        ring_.clear();
        playedFrames_.store(0, std::memory_order_release);
        baseClockSec_.store(std::max(0.0, startPosSec), std::memory_order_release);
        urlExpiredOut = false;

        activeGen = generation_.load(std::memory_order_acquire);
        const bool isHttp = (stream.url.rfind("http://", 0) == 0 || stream.url.rfind("https://", 0) == 0);

        if (isHttp) {
            httpReader = std::make_unique<HttpRangeAvio>();
            httpReader->http = http_;
            httpReader->stream = stream;
            httpReader->cacheOpt = cacheOpt;
            httpReader->generation = &generation_;
            httpReader->myGen = activeGen;
            httpReader->quitting = &quitting_;
            httpReader->netState = &netState_;
            httpReader->retryCount = &retryCount_;
            httpReader->netSpeedKBps = &netSpeedKBps_;
            httpReader->ring = &ring_;

            // Prefetch initial block to warm up header & size
            if (!httpReader->fetchChunkAt(0)) {
                urlExpiredOut = httpReader->urlExpired;
                std::lock_guard<std::mutex> el(errMutex_);
                lastError_ = urlExpiredOut ? "音频直链已过期" : "在线音频流连接超时或失败";
                return false;
            }

            constexpr int kAvioBufSize = 32768;
            auto* ioBuf = static_cast<std::uint8_t*>(av_malloc(kAvioBufSize));
            avioCtx = avio_alloc_context(
                ioBuf, kAvioBufSize, 0, httpReader.get(),
                &HttpRangeAvio::readPacket, nullptr, &HttpRangeAvio::seekPacket);
            fmtCtx = avformat_alloc_context();
            fmtCtx->pb = avioCtx;
            fmtCtx->flags |= AVFMT_FLAG_CUSTOM_IO;
            fmtCtx->interrupt_callback.callback = &HttpRangeAvio::interruptCb;
            fmtCtx->interrupt_callback.opaque = httpReader.get();
            if (avformat_open_input(&fmtCtx, nullptr, nullptr, nullptr) < 0) {
                urlExpiredOut = httpReader->urlExpired;
                std::lock_guard<std::mutex> el(errMutex_);
                lastError_ = "无法解析在线音频封装格式";
                closeDecoder();
                return false;
            }
        } else {
            netState_.store(cacheOpt.isCachedLocal ? BgNetState::CachedLocal : BgNetState::LocalFile,
                            std::memory_order_release);
            bufferPercent_.store(100, std::memory_order_release);
            retryCount_.store(0, std::memory_order_release);
            netSpeedKBps_.store(0, std::memory_order_release);
            if (avformat_open_input(&fmtCtx, stream.url.c_str(), nullptr, nullptr) < 0) {
                std::lock_guard<std::mutex> el(errMutex_);
                lastError_ = "无法打开本地音频文件";
                closeDecoder();
                return false;
            }
        }

        if (avformat_find_stream_info(fmtCtx, nullptr) < 0) {
            std::lock_guard<std::mutex> el(errMutex_);
            lastError_ = "读取音频流信息失败";
            closeDecoder();
            return false;
        }

        const AVCodec* decoder = nullptr;
        audioStreamIdx = av_find_best_stream(fmtCtx, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
        if (audioStreamIdx < 0 || !decoder) {
            std::lock_guard<std::mutex> el(errMutex_);
            lastError_ = "未找到可用音频解码器";
            closeDecoder();
            return false;
        }

        AVStream* st = fmtCtx->streams[audioStreamIdx];
        codecCtx = avcodec_alloc_context3(decoder);
        avcodec_parameters_to_context(codecCtx, st->codecpar);
        codecCtx->thread_count = 2;
        if (avcodec_open2(codecCtx, decoder, nullptr) < 0) {
            std::lock_guard<std::mutex> el(errMutex_);
            lastError_ = "打开音频解码器失败";
            closeDecoder();
            return false;
        }

        AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
        AVChannelLayout inLayout{};
        if (codecCtx->ch_layout.nb_channels > 0) {
            av_channel_layout_copy(&inLayout, &codecCtx->ch_layout);
        } else {
            av_channel_layout_default(&inLayout, 2);
        }

        int swrRet = swr_alloc_set_opts2(
            &swrCtx,
            &outLayout, AV_SAMPLE_FMT_FLT, kOutSampleRate,
            &inLayout, codecCtx->sample_fmt, codecCtx->sample_rate > 0 ? codecCtx->sample_rate : kOutSampleRate,
            0, nullptr);
        av_channel_layout_uninit(&inLayout);
        if (swrRet < 0 || !swrCtx || swr_init(swrCtx) < 0) {
            std::lock_guard<std::mutex> el(errMutex_);
            lastError_ = "音频重采样器初始化失败";
            closeDecoder();
            return false;
        }

        double dur = fallbackDur;
        if (fmtCtx->duration > 0) {
            dur = static_cast<double>(fmtCtx->duration) / static_cast<double>(AV_TIME_BASE);
        } else if (st->duration > 0 && st->time_base.den > 0) {
            dur = static_cast<double>(st->duration) * av_q2d(st->time_base);
        }
        durationSec_.store(std::max(0.0, dur), std::memory_order_release);
        if (startPosSec > 0.25 && st->time_base.den > 0) {
            const double safeTarget = (dur > 1.0) ? std::min(startPosSec, dur - 0.5) : startPosSec;
            const std::int64_t baseTs = (st->start_time != AV_NOPTS_VALUE) ? st->start_time : 0;
            const std::int64_t ts = baseTs + static_cast<std::int64_t>(safeTarget / av_q2d(st->time_base));
            bool seekOk = (av_seek_frame(fmtCtx, audioStreamIdx, ts, AVSEEK_FLAG_BACKWARD) >= 0);
            if (!seekOk && httpReader && !httpReader->ioError && !httpReader->urlExpired &&
                httpReader->totalSize > 4096 && dur > 1.0) {
                const double ratio = std::clamp(safeTarget / dur, 0.0, 0.985);
                const std::int64_t bytePos = static_cast<std::int64_t>(ratio * static_cast<double>(httpReader->totalSize));
                seekOk = (av_seek_frame(fmtCtx, audioStreamIdx, bytePos, AVSEEK_FLAG_BYTE) >= 0);
            }
            if (seekOk) {
                avcodec_flush_buffers(codecCtx);
                baseClockSec_.store(safeTarget, std::memory_order_release);
            } else if (httpReader && (httpReader->ioError || httpReader->urlExpired)) {
                urlExpiredOut = httpReader->urlExpired;
                std::lock_guard<std::mutex> el(errMutex_);
                lastError_ = urlExpiredOut ? "音频直链已过期" : "断点定位重连失败";
                closeDecoder();
                return false;
            } else {
                baseClockSec_.store(0.0, std::memory_order_release);
            }
        }
        healthyPlayMs_.store(0, std::memory_order_release);
        state_.store(paused_.load(std::memory_order_acquire) ? PlaybackState::Paused : PlaybackState::Playing,
                     std::memory_order_release);
        return true;
    };

    std::vector<float> resampledBuf(8192 * 2);

    while (!quitting_.load(std::memory_order_acquire)) {
        StreamInfo openReq;
        double openDur = 0.0;
        double openStartPos = 0.0;
        StreamCacheOptions openCacheOpt{};
        bool doOpen = false, doStop = false, doSeek = false;
        double seekSec = 0.0;

        {
            std::unique_lock<std::mutex> lock(cmdMutex_);
            if (!fmtCtx || eofReached) {
                cmdCv_.wait_for(lock, std::chrono::milliseconds(40), [&]() {
                    return quitting_.load(std::memory_order_acquire) ||
                           hasPendingOpen_ || hasPendingStop_ || hasPendingSeek_;
                });
            }
            if (hasPendingStop_) {
                doStop = true;
                hasPendingStop_ = false;
            }
            if (hasPendingOpen_) {
                doOpen = true;
                openReq = pendingStream_;
                openDur = pendingDuration_;
                openStartPos = pendingStartPos_;
                openCacheOpt = pendingCacheOpt_;
                hasPendingOpen_ = false;
            }
            if (hasPendingSeek_) {
                doSeek = true;
                seekSec = pendingSeekSec_;
                hasPendingSeek_ = false;
            }
        }

        if (quitting_.load(std::memory_order_acquire)) break;

        if (doStop) {
            closeDecoder();
            continue;
        }

        if (doOpen) {
            bool urlExpired = false;
            if (!openDecoder(openReq, openDur, openStartPos, openCacheOpt, urlExpired)) {
                if (generation_.load(std::memory_order_acquire) == activeGen && !quitting_.load(std::memory_order_acquire)) {
                    netState_.store(BgNetState::NetError, std::memory_order_release);
                    state_.store(PlaybackState::Error, std::memory_order_release);
                    const bool isHttpUrl = (openReq.url.rfind("http://", 0) == 0 || openReq.url.rfind("https://", 0) == 0);
                    if (isHttpUrl) {
                        std::function<void(double, bool)> rcb;
                        {
                            std::lock_guard<std::mutex> cl(cbMutex_);
                            rcb = onStreamNeedRecover_;
                        }
                        if (rcb) rcb(openStartPos, urlExpired);
                    }
                }
            }
            continue;
        }

        if (!fmtCtx || !codecCtx || !swrCtx) continue;

        if (doSeek) {
            AVStream* st = fmtCtx->streams[audioStreamIdx];
            const std::int64_t baseTs = (st->start_time != AV_NOPTS_VALUE) ? st->start_time : 0;
            std::int64_t ts = baseTs + static_cast<std::int64_t>(seekSec / av_q2d(st->time_base));
            if (av_seek_frame(fmtCtx, audioStreamIdx, ts, AVSEEK_FLAG_BACKWARD) >= 0) {
                avcodec_flush_buffers(codecCtx);
                ring_.clear();
                baseClockSec_.store(seekSec, std::memory_order_release);
                playedFrames_.store(0, std::memory_order_release);
                eofReached = false;
            }
        }

        if (eofReached) {
            if (ring_.availableReadFrames() == 0 && state() == PlaybackState::Playing) {
                state_.store(PlaybackState::Ended, std::memory_order_release);
                std::function<void()> cb;
                {
                    std::lock_guard<std::mutex> cl(cbMutex_);
                    cb = onTrackEnded_;
                }
                if (cb) cb();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        // Update live ring buffer percentage for UI indicator
        if (httpReader) {
            const std::size_t fill = ring_.availableReadFrames();
            const int pct = std::clamp<int>(static_cast<int>((fill * 100) / 57600), 0, 100);
            bufferPercent_.store(static_cast<std::uint8_t>(pct), std::memory_order_release);
        }

        // Back-pressure when ring buffer already has >1.2s of audio
        if (ring_.availableWriteFrames() < 4096) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        int r = av_read_frame(fmtCtx, packet);
        if (r < 0) {
            const bool interrupted = (generation_.load(std::memory_order_acquire) != activeGen ||
                                      quitting_.load(std::memory_order_acquire));
            const bool netFailed = httpReader && (httpReader->ioError || httpReader->urlExpired);
            const bool urlExp = httpReader && httpReader->urlExpired;
            if (!interrupted && netFailed) {
                const double curPos = currentTimeSec();
                {
                    std::lock_guard<std::mutex> el(errMutex_);
                    lastError_ = urlExp ? "音频直链已过期，正在刷新" : "网络连接中断，尝试断点续播";
                }
                closeDecoder();
                netState_.store(BgNetState::NetError, std::memory_order_release);
                netSpeedKBps_.store(0, std::memory_order_release);
                state_.store(PlaybackState::Error, std::memory_order_release);
                std::function<void(double, bool)> rcb;
                {
                    std::lock_guard<std::mutex> cl(cbMutex_);
                    rcb = onStreamNeedRecover_;
                }
                if (rcb) rcb(curPos, urlExp);
                continue;
            }
            avcodec_send_packet(codecCtx, nullptr);
            eofReached = true;
        } else {
            if (packet->stream_index != audioStreamIdx) {
                av_packet_unref(packet);
                continue;
            }
            avcodec_send_packet(codecCtx, packet);
            av_packet_unref(packet);
        }

        while (avcodec_receive_frame(codecCtx, frame) == 0) {
            const int maxOut = swr_get_out_samples(swrCtx, frame->nb_samples) + 64;
            if (static_cast<std::size_t>(maxOut * 2) > resampledBuf.size()) {
                resampledBuf.resize(static_cast<std::size_t>(maxOut * 2));
            }
            std::uint8_t* outPlanes[1] = {reinterpret_cast<std::uint8_t*>(resampledBuf.data())};
            int outFrames = swr_convert(
                swrCtx,
                outPlanes, maxOut,
                const_cast<const std::uint8_t**>(frame->extended_data), frame->nb_samples);
            av_frame_unref(frame);

            int written = 0;
            while (written < outFrames && !quitting_.load(std::memory_order_acquire) &&
                   generation_.load(std::memory_order_acquire) == activeGen) {
                std::size_t n = ring_.writeFrames(
                    resampledBuf.data() + static_cast<std::size_t>(written * 2),
                    static_cast<std::size_t>(outFrames - written));
                written += static_cast<int>(n);
                if (written < outFrames) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }
        }
    }

    closeDecoder();
    av_frame_free(&frame);
    av_packet_free(&packet);
#else
    while (!quitting_.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#endif
}

void AudioEngine::outputThreadMain() {
#if defined(__SWITCH__)
    static const AudioRendererConfig kConfig = {
        .output_rate = AudioRendererOutputRate_48kHz,
        .num_voices = 4,
        .num_effects = 0,
        .num_sinks = 1,
        .num_mix_objs = 1,
        .num_mix_buffers = 2,
    };

    if (R_FAILED(audrenInitialize(&kConfig))) {
        std::lock_guard<std::mutex> el(errMutex_);
        lastError_ = "Switch audren 初始化失败";
        state_.store(PlaybackState::Error, std::memory_order_release);
        return;
    }

    AudioDriver drv{};
    if (R_FAILED(audrvCreate(&drv, &kConfig, 2))) {
        audrenExit();
        std::lock_guard<std::mutex> el(errMutex_);
        lastError_ = "Switch audrv 创建失败";
        state_.store(PlaybackState::Error, std::memory_order_release);
        return;
    }

    const std::size_t rawMusicBytes = kWaveBufCount * kBytesPerBuf;
    const std::size_t musicPoolBytes = (rawMusicBytes + AUDREN_MEMPOOL_ALIGNMENT - 1) & ~(std::size_t(AUDREN_MEMPOOL_ALIGNMENT) - 1);
    const std::size_t rawSfxBytes = kSfxWaveBufCount * kSfxBytesPerBuf;
    const std::size_t sfxPoolBytes = (rawSfxBytes + AUDREN_MEMPOOL_ALIGNMENT - 1) & ~(std::size_t(AUDREN_MEMPOOL_ALIGNMENT) - 1);
    const std::size_t totalPoolSize = musicPoolBytes + sfxPoolBytes;
    void* mempoolPtr = memalign(AUDREN_MEMPOOL_ALIGNMENT, totalPoolSize);
    if (!mempoolPtr) {
        audrvClose(&drv);
        audrenExit();
        return;
    }
    std::memset(mempoolPtr, 0, totalPoolSize);

    int mpid = audrvMemPoolAdd(&drv, mempoolPtr, totalPoolSize);
    audrvMemPoolAttach(&drv, mpid);

    static const u8 kSinkChannels[2] = {0, 1};
    audrvDeviceSinkAdd(&drv, AUDREN_DEFAULT_DEVICE_NAME, 2, kSinkChannels);

    audrvUpdate(&drv);
    audrenStartAudioRenderer();

    // Voice 0: Music stream (FFmpeg + DSP + Crossfade)
    audrvVoiceInit(&drv, 0, 2, PcmFormat_Int16, kOutSampleRate);
    audrvVoiceSetDestinationMix(&drv, 0, AUDREN_FINAL_MIX_ID);
    audrvVoiceSetMixFactor(&drv, 0, 1.0f, 0, 0);
    audrvVoiceSetMixFactor(&drv, 0, 1.0f, 1, 1);
    audrvVoiceSetVolume(&drv, 0, 1.0f);
    audrvVoiceStart(&drv, 0);

    // Voice 1: Dedicated always-active Switch UI SFX mixer (never paused when music pauses)
    audrvVoiceInit(&drv, 1, 2, PcmFormat_Int16, kOutSampleRate);
    audrvVoiceSetDestinationMix(&drv, 1, AUDREN_FINAL_MIX_ID);
    audrvVoiceSetMixFactor(&drv, 1, 1.0f, 0, 0);
    audrvVoiceSetMixFactor(&drv, 1, 1.0f, 1, 1);
    audrvVoiceSetVolume(&drv, 1, 1.0f);
    audrvVoiceStart(&drv, 1);

    AudioDriverWaveBuf waveBufs[kWaveBufCount]{};
    for (int i = 0; i < kWaveBufCount; ++i) {
        waveBufs[i].data_raw = mempoolPtr;
        waveBufs[i].size = totalPoolSize;
        waveBufs[i].start_sample_offset = static_cast<s32>(i * kFramesPerBuf);
        waveBufs[i].end_sample_offset = static_cast<s32>((i + 1) * kFramesPerBuf);
        waveBufs[i].is_looping = false;
    }

    const std::size_t sfxFrameBase = musicPoolBytes / (2 * sizeof(std::int16_t));
    auto* sfxBasePtr = static_cast<std::uint8_t*>(mempoolPtr) + musicPoolBytes;
    AudioDriverWaveBuf sfxWaveBufs[kSfxWaveBufCount]{};
    for (int i = 0; i < kSfxWaveBufCount; ++i) {
        sfxWaveBufs[i].data_raw = mempoolPtr;
        sfxWaveBufs[i].size = totalPoolSize;
        sfxWaveBufs[i].start_sample_offset = static_cast<s32>(sfxFrameBase + i * kSfxFramesPerBuf);
        sfxWaveBufs[i].end_sample_offset = static_cast<s32>(sfxFrameBase + (i + 1) * kSfxFramesPerBuf);
        sfxWaveBufs[i].is_looping = false;
    }

    std::vector<float> workFloat(kFramesPerBuf * 2, 0.0f);
    auto* poolS16 = static_cast<std::int16_t*>(mempoolPtr);
    auto* sfxPoolS16 = reinterpret_cast<std::int16_t*>(sfxBasePtr);

    while (!quitting_.load(std::memory_order_acquire)) {
        const bool isPaused = paused_.load(std::memory_order_acquire);
        audrvVoiceSetPaused(&drv, 0, isPaused);

        if (!isPaused) {
            for (int i = 0; i < kWaveBufCount; ++i) {
                if (waveBufs[i].state == AudioDriverWaveBufState_Free ||
                    waveBufs[i].state == AudioDriverWaveBufState_Done) {
                    std::size_t got = ring_.readFrames(workFloat.data(), kFramesPerBuf);
                    if (got < kFramesPerBuf) {
                        std::memset(workFloat.data() + got * 2, 0, (kFramesPerBuf - got) * 2 * sizeof(float));
                    }

                    // Mix smooth crossfade fade-out tail if transitioning between tracks
                    {
                        std::lock_guard<std::mutex> fl(fadeMutex_);
                        if (fadeOutPos_ < fadeOutTail_.size() / 2) {
                            const std::size_t totalTail = fadeOutTail_.size() / 2;
                            const std::size_t n = std::min(kFramesPerBuf, totalTail - fadeOutPos_);
                            for (std::size_t k = 0; k < n; ++k) {
                                float t = static_cast<float>(fadeOutPos_ + k) / static_cast<float>(std::max<std::size_t>(1, totalTail));
                                float outGain = std::cos(t * 1.5707963f);
                                float inGain = std::sin(t * 1.5707963f);
                                workFloat[k * 2 + 0] = workFloat[k * 2 + 0] * inGain + fadeOutTail_[(fadeOutPos_ + k) * 2 + 0] * outGain;
                                workFloat[k * 2 + 1] = workFloat[k * 2 + 1] * inGain + fadeOutTail_[(fadeOutPos_ + k) * 2 + 1] * outGain;
                            }
                            fadeOutPos_ += n;
                            if (fadeOutPos_ >= totalTail) {
                                fadeOutTail_.clear();
                                fadeOutPos_ = 0;
                            }
                        }
                    }

                    std::int16_t* dst = poolS16 + i * kFramesPerBuf * 2;
                    dsp_.processAndConvertToInt16(workFloat.data(), dst, kFramesPerBuf);
                    armDCacheFlush(dst, kBytesPerBuf);

                    audrvVoiceAddWaveBuf(&drv, 0, &waveBufs[i]);
                    if (got > 0) {
                        playedFrames_.fetch_add(got, std::memory_order_release);
                        const std::uint32_t prevMs = healthyPlayMs_.load(std::memory_order_relaxed);
                        if (prevMs < 600000u) {
                            healthyPlayMs_.store(prevMs + 21u, std::memory_order_release);
                        }
                    }
                }
            }
        }

        // Feed Voice 1 on-demand with <=2 buffers in flight (~10ms latency, zero CPU when idle)
        if (sfx_.hasActive()) {
            int inFlight = 0;
            for (int i = 0; i < kSfxWaveBufCount; ++i) {
                if (sfxWaveBufs[i].state == AudioDriverWaveBufState_Queued ||
                    sfxWaveBufs[i].state == AudioDriverWaveBufState_Playing) {
                    ++inFlight;
                }
            }
            for (int i = 0; i < kSfxWaveBufCount && inFlight < 2 && sfx_.hasActive(); ++i) {
                if (sfxWaveBufs[i].state == AudioDriverWaveBufState_Free ||
                    sfxWaveBufs[i].state == AudioDriverWaveBufState_Done) {
                    std::int16_t* dst = sfxPoolS16 + i * kSfxFramesPerBuf * 2;
                    if (sfx_.renderInt16(dst, kSfxFramesPerBuf)) {
                        armDCacheFlush(dst, kSfxBytesPerBuf);
                        audrvVoiceAddWaveBuf(&drv, 1, &sfxWaveBufs[i]);
                        ++inFlight;
                    }
                }
            }
        }

        audrvUpdate(&drv);
        audrenWaitFrame();
    }

    audrvVoiceStop(&drv, 1);
    audrvVoiceStop(&drv, 0);
    audrvUpdate(&drv);
    audrvMemPoolDetach(&drv, mpid);
    audrvMemPoolRemove(&drv, mpid);
    audrvUpdate(&drv);
    audrvClose(&drv);
    audrenExit();
    std::free(mempoolPtr);
#else
    while (!quitting_.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
#endif
}

} // namespace folia::app
