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
// Custom HTTP AVIO reader with dedicated unthrottled full-bandwidth 0->EOF background downloader:
// - When disk cache is enabled (limitMb > 0), immediately launches a background thread that downloads
//   the entire song at full Switch Wi-Fi speed into `.part` and atomically promotes to `.dat` mid-song
//   as soon as EOF arrives (completely decoupled from FFmpeg decode back-pressure and mid-track seeks!).
// - Falls back to on-demand 512 KiB Range chunks only when disk caching is explicitly turned off (limitMb == 0).
struct HttpRangeAvio {
    std::shared_ptr<IHttpClient> http;
    StreamInfo stream;
    StreamCacheOptions cacheOpt;
    std::atomic<std::uint64_t>* generation = nullptr;
    std::uint64_t myGen = 0;
    std::atomic<bool>* quitting = nullptr;
    std::atomic<BgNetState>* netState = nullptr;
    std::atomic<std::uint8_t>* bufferPercent = nullptr;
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
    static constexpr std::size_t kFarSeekBytes = 256 * 1024;

    // Dedicated unthrottled background full-song spooler state
    mutable std::mutex dlMutex_;
    std::condition_variable dlCv_;
    std::mutex readFpMutex_;
    std::FILE* readFp_ = nullptr;
    std::string readFpPath_;
    std::vector<char> readStdioBuf_;

    bool spoolMode_ = false;
    bool dlClosing_ = false;
    bool dlDone_ = false;
    bool dlFailed_ = false;
    bool dlUrlExpired_ = false;
    bool spoolCommitted_ = false;
    std::string spoolFilePath_;
    std::int64_t dlTotalSize_ = -1;
    std::int64_t dlWritten_ = 0;
    std::int64_t dlFlushed_ = 0;
    std::atomic<bool> readerWaitingForSpool_{false};

#if defined(__SWITCH__)
    pthread_t dlThread_{};
    bool dlThreadStarted_ = false;
    static void* dlThreadEntry(void* arg) {
        static_cast<HttpRangeAvio*>(arg)->downloadThreadMain();
        return nullptr;
    }
#else
    std::thread dlThread_;
    bool dlThreadStarted_ = false;
#endif

    ~HttpRangeAvio() {
        stopAsyncDownload();
    }

    bool isSpooling() const { return spoolMode_; }

    bool isAborted() const {
        return (quitting && quitting->load(std::memory_order_acquire)) ||
               (generation && generation->load(std::memory_order_acquire) != myGen);
    }

    bool startInitialLoad() {
        if (cacheOpt.cache && !cacheOpt.cacheKey.empty() && cacheOpt.cache->limitMb() > 0) {
            const std::string partPath = cacheOpt.cache->beginPartPath(cacheOpt.cacheKey);
            if (!partPath.empty()) {
                spoolMode_ = true;
                spoolFilePath_ = partPath;
                dlClosing_ = false;
                dlDone_ = false;
                dlFailed_ = false;
                dlUrlExpired_ = false;
                spoolCommitted_ = false;
                dlTotalSize_ = -1;
                dlWritten_ = 0;
                dlFlushed_ = 0;
                readerWaitingForSpool_.store(false, std::memory_order_release);

                if (netState) netState->store(BgNetState::Connecting, std::memory_order_release);
                if (bufferPercent) bufferPercent->store(0, std::memory_order_release);
                if (retryCount) retryCount->store(0, std::memory_order_release);
                if (netSpeedKBps) netSpeedKBps->store(0, std::memory_order_release);

#if defined(__SWITCH__)
                pthread_attr_t attr;
                pthread_attr_init(&attr);
                pthread_attr_setstacksize(&attr, 256 * 1024);
                dlThreadStarted_ = (pthread_create(&dlThread_, &attr, &HttpRangeAvio::dlThreadEntry, this) == 0);
                pthread_attr_destroy(&attr);
                if (!dlThreadStarted_) {
                    spoolMode_ = false;
                    spoolFilePath_.clear();
                }
#else
                dlThread_ = std::thread(&HttpRangeAvio::downloadThreadMain, this);
                dlThreadStarted_ = true;
#endif
                if (spoolMode_) {
                    // Wait only for initial 48 KiB header warmup (or fast EOF) so playback starts in <100ms
                    // while dlThread continues pulling 100% of the song at full Wi-Fi bandwidth!
                    std::unique_lock<std::mutex> lock(dlMutex_);
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
                    while (!isAborted() && !dlClosing_) {
                        if (dlFlushed_ >= 48 * 1024 || (dlDone_ && dlFlushed_ > 0)) {
                            if (dlTotalSize_ > 0) totalSize = dlTotalSize_;
                            return true;
                        }
                        if (dlFailed_ || (dlDone_ && dlFlushed_ == 0)) {
                            urlExpired = dlUrlExpired_;
                            ioError = true;
                            lock.unlock();
                            stopAsyncDownload();
                            return false;
                        }
                        if (!spoolMode_) {
                            // Oversized vs finite cap -> seamlessly fall back to unspooled Range mode
                            lock.unlock();
                            stopAsyncDownload();
                            return fetchChunkAt(0);
                        }
                        if (std::chrono::steady_clock::now() >= deadline) {
                            if (dlFlushed_ >= 4096) {
                                if (dlTotalSize_ > 0) totalSize = dlTotalSize_;
                                return true;
                            }
                            ioError = true;
                            lock.unlock();
                            stopAsyncDownload();
                            return false;
                        }
                        dlCv_.wait_for(lock, std::chrono::milliseconds(30));
                    }
                    lock.unlock();
                    stopAsyncDownload();
                    return false;
                }
            }
        }
        return fetchChunkAt(0);
    }

    void stopAsyncDownload() {
        {
            std::lock_guard<std::mutex> lock(dlMutex_);
            dlClosing_ = true;
        }
        dlCv_.notify_all();

        if (dlThreadStarted_) {
#if defined(__SWITCH__)
            pthread_join(dlThread_, nullptr);
#else
            if (dlThread_.joinable()) dlThread_.join();
#endif
            dlThreadStarted_ = false;
        }

        {
            std::lock_guard<std::mutex> rl(readFpMutex_);
            if (readFp_) {
                std::fclose(readFp_);
                readFp_ = nullptr;
            }
            readFpPath_.clear();
            readStdioBuf_.clear();
            readStdioBuf_.shrink_to_fit();
        }

        std::string spPath;
        bool committed = false;
        bool done = false;
        std::int64_t finalWritten = 0;
        std::int64_t expectedTot = -1;
        {
            std::lock_guard<std::mutex> lock(dlMutex_);
            spPath = std::move(spoolFilePath_);
            committed = spoolCommitted_;
            done = dlDone_ && !dlFailed_;
            finalWritten = dlWritten_;
            expectedTot = dlTotalSize_;
            spoolFilePath_.clear();
            spoolMode_ = false;
        }

        if (!committed && !spPath.empty() && cacheOpt.cache) {
            const bool validFull = done &&
                ((expectedTot > 0 && finalWritten == expectedTot) || (expectedTot <= 0 && finalWritten >= 2048));
            if (validFull) {
                cacheOpt.cache->commitPartFile(cacheOpt.cacheKey, spPath, static_cast<std::uint64_t>(finalWritten));
            } else {
                cacheOpt.cache->abortPartFile(spPath);
            }
        }
    }

    void downloadThreadMain() {
        std::string partPath;
        {
            std::lock_guard<std::mutex> lock(dlMutex_);
            partPath = spoolFilePath_;
        }
        std::FILE* wfp = std::fopen(partPath.c_str(), "wb");
        if (!wfp) {
            std::lock_guard<std::mutex> lock(dlMutex_);
            spoolMode_ = false;
            dlCv_.notify_all();
            return;
        }

        std::vector<char> wbuf(256 * 1024); // 256 KiB SD write buffer for maximum sequential throughput
        std::setvbuf(wfp, wbuf.data(), _IOFBF, wbuf.size());

        std::int64_t written = 0;
        std::int64_t flushed = 0;
        int consecutiveErrors = 0;

        auto flushWriter = [&]() {
            if (wfp && flushed < written) {
                std::fflush(wfp);
                flushed = written;
            }
        };

        auto speedStart = std::chrono::steady_clock::now();
        std::uint64_t speedBytes = 0;

        while (!isAborted()) {
            {
                std::lock_guard<std::mutex> lock(dlMutex_);
                if (dlClosing_) break;
                if (dlTotalSize_ > 0 && written >= dlTotalSize_) break;
            }

            if (consecutiveErrors > 0) {
                if (netState) netState->store(BgNetState::Reconnecting, std::memory_order_release);
                if (retryCount) retryCount->store(static_cast<std::uint8_t>(std::min(consecutiveErrors, 9)), std::memory_order_release);
            } else if (written == 0) {
                if (netState) netState->store(BgNetState::Connecting, std::memory_order_release);
            }

            HttpRequest req;
            req.method = "GET";
            req.url = stream.url;
            req.timeoutMs = 15000;
            for (const auto& [k, v] : stream.headers) req.headers[k] = v;
            req.headers["Range"] = "bytes=" + std::to_string(written) + "-";

            bool hitExpired = false;
            bool hitRangeEof = false;
            bool capExceeded = false;
            bool receivedAny = false;
            std::int64_t skipPrefix = 0;

            auto resp = http->streamGetWithMeta(
                req,
                [&](int statusCode, std::int64_t contentLen, std::int64_t totalRangeSz) -> bool {
                    if (isAborted()) return false;
                    {
                        std::lock_guard<std::mutex> lock(dlMutex_);
                        if (dlClosing_) return false;
                    }
                    if (statusCode == 401 || statusCode == 403 || statusCode == 410) {
                        hitExpired = true;
                        return false;
                    }
                    if (statusCode == 416 && written > 0) {
                        hitRangeEof = true;
                        return false;
                    }
                    if (statusCode == 206 || statusCode == 200) {
                        std::int64_t knownTot = -1;
                        if (statusCode == 206) {
                            if (totalRangeSz > 0) knownTot = totalRangeSz;
                            else if (contentLen > 0) knownTot = written + contentLen;
                        } else {
                            if (contentLen > 0) knownTot = contentLen;
                            if (written > 0) {
                                if (written <= 16 * 1024 * 1024) skipPrefix = written;
                                else return false;
                            }
                        }

                        if (knownTot > 0 && cacheOpt.cache) {
                            const std::uint32_t limMb = cacheOpt.cache->limitMb();
                            if (limMb > 0 && limMb < AudioCacheManager::kUnlimitedLimitMb) {
                                const std::uint64_t limBytes = static_cast<std::uint64_t>(limMb) * 1024ULL * 1024ULL;
                                if (static_cast<std::uint64_t>(knownTot) > limBytes) {
                                    capExceeded = true;
                                    return false;
                                }
                            }
                        }

                        std::lock_guard<std::mutex> lock(dlMutex_);
                        if (knownTot > 0) dlTotalSize_ = knownTot;
                        return true;
                    }
                    return false;
                },
                [&](const std::uint8_t* data, std::size_t sz) -> bool {
                    if (isAborted()) return false;
                    {
                        std::lock_guard<std::mutex> lock(dlMutex_);
                        if (dlClosing_) return false;
                    }
                    if (sz == 0) return true;

                    if (skipPrefix > 0) {
                        const std::size_t drop = static_cast<std::size_t>(
                            std::min<std::int64_t>(static_cast<std::int64_t>(sz), skipPrefix));
                        data += drop;
                        sz -= drop;
                        skipPrefix -= static_cast<std::int64_t>(drop);
                        if (sz == 0) return true;
                    }

                    receivedAny = true;
                    if (consecutiveErrors > 0) {
                        consecutiveErrors = 0;
                        if (retryCount) retryCount->store(0, std::memory_order_release);
                    }

                    speedBytes += sz;
                    const auto now = std::chrono::steady_clock::now();
                    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - speedStart).count();
                    if (elapsedMs >= 500) {
                        if (netSpeedKBps) {
                            const double kbps = (static_cast<double>(speedBytes) / 1024.0) /
                                                (static_cast<double>(elapsedMs) / 1000.0);
                            netSpeedKBps->store(static_cast<std::uint16_t>(std::clamp(kbps, 0.0, 65535.0)),
                                                std::memory_order_release);
                        }
                        speedStart = now;
                        speedBytes = 0;
                    }

                    if (std::fwrite(data, 1, sz, wfp) != sz) {
                        capExceeded = true;
                        return false;
                    }
                    written += static_cast<std::int64_t>(sz);

                    const bool doFlush =
                        (written <= 64 * 1024) ||
                        ((written - flushed) >= 256 * 1024) ||
                        readerWaitingForSpool_.exchange(false, std::memory_order_acq_rel);
                    if (doFlush) {
                        flushWriter();
                    }

                    {
                        std::lock_guard<std::mutex> lock(dlMutex_);
                        dlWritten_ = written;
                        dlFlushed_ = flushed;
                        if (dlTotalSize_ > 0 && bufferPercent) {
                            const int pct = std::clamp<int>(static_cast<int>((written * 100) / dlTotalSize_), 0, 99);
                            bufferPercent->store(static_cast<std::uint8_t>(pct), std::memory_order_release);
                        }
                    }
                    if (flushed >= 48 * 1024 && netState) {
                        netState->store(BgNetState::Streaming, std::memory_order_release);
                    }
                    dlCv_.notify_all();
                    return true;
                },
                [this]() -> bool {
                    if (isAborted()) return true;
                    std::lock_guard<std::mutex> lock(dlMutex_);
                    return dlClosing_;
                });

            flushWriter();
            {
                std::lock_guard<std::mutex> lock(dlMutex_);
                dlWritten_ = written;
                dlFlushed_ = flushed;
            }
            dlCv_.notify_all();

            if (isAborted()) break;

            if (capExceeded) {
                std::fclose(wfp);
                wfp = nullptr;
                wbuf.clear();
                wbuf.shrink_to_fit();
                {
                    std::lock_guard<std::mutex> rl(readFpMutex_);
                    if (readFp_) {
                        std::fclose(readFp_);
                        readFp_ = nullptr;
                    }
                    readFpPath_.clear();
                }
                if (cacheOpt.cache) cacheOpt.cache->abortPartFile(partPath);
                std::lock_guard<std::mutex> lock(dlMutex_);
                spoolFilePath_.clear();
                spoolMode_ = false;
                dlCv_.notify_all();
                return;
            }

            std::int64_t curTot = -1;
            {
                std::lock_guard<std::mutex> lock(dlMutex_);
                if (dlClosing_) break;
                if (hitRangeEof && dlTotalSize_ < 0) dlTotalSize_ = written;
                curTot = dlTotalSize_;
            }

            const bool complete =
                hitRangeEof ||
                (curTot > 0 && written >= curTot) ||
                (curTot < 0 && receivedAny && resp.error.empty() && (resp.statusCode == 200 || resp.statusCode == 206));

            if (complete) {
                std::fclose(wfp);
                wfp = nullptr;
                wbuf.clear();
                wbuf.shrink_to_fit();

                // Atomically promote .part -> .dat immediately mid-song!
                std::string newDatPath;
                bool promoted = false;
                if (cacheOpt.cache && written >= 2048) {
                    std::lock_guard<std::mutex> rl(readFpMutex_);
                    if (readFp_) {
                        std::fclose(readFp_);
                        readFp_ = nullptr;
                    }
                    readFpPath_.clear();
                    if (cacheOpt.cache->commitPartFile(cacheOpt.cacheKey, partPath, static_cast<std::uint64_t>(written))) {
                        newDatPath = cacheOpt.cache->committedPath(cacheOpt.cacheKey);
                        promoted = !newDatPath.empty();
                    }
                }

                {
                    std::lock_guard<std::mutex> lock(dlMutex_);
                    if (dlTotalSize_ < 0) dlTotalSize_ = written;
                    dlWritten_ = written;
                    dlFlushed_ = written;
                    dlDone_ = true;
                    if (promoted) {
                        spoolFilePath_ = std::move(newDatPath);
                        spoolCommitted_ = true;
                    }
                }
                if (netSpeedKBps) netSpeedKBps->store(0, std::memory_order_release);
                if (bufferPercent) bufferPercent->store(100, std::memory_order_release);
                if (netState) {
                    netState->store(promoted ? BgNetState::CachedLocal : BgNetState::Streaming, std::memory_order_release);
                }
                dlCv_.notify_all();
                return;
            }

            if (hitExpired) {
                if (wfp) { std::fclose(wfp); wfp = nullptr; }
                std::lock_guard<std::mutex> lock(dlMutex_);
                dlUrlExpired_ = true;
                dlFailed_ = true;
                dlDone_ = true;
                if (netSpeedKBps) netSpeedKBps->store(0, std::memory_order_release);
                if (netState) netState->store(BgNetState::NetError, std::memory_order_release);
                dlCv_.notify_all();
                return;
            }

            if (receivedAny) {
                consecutiveErrors = 0;
            } else {
                ++consecutiveErrors;
                if (consecutiveErrors > 4) {
                    if (wfp) { std::fclose(wfp); wfp = nullptr; }
                    std::lock_guard<std::mutex> lock(dlMutex_);
                    dlFailed_ = true;
                    dlDone_ = true;
                    if (netSpeedKBps) netSpeedKBps->store(0, std::memory_order_release);
                    if (netState) netState->store(BgNetState::NetError, std::memory_order_release);
                    dlCv_.notify_all();
                    return;
                }
            }

            if (netSpeedKBps) netSpeedKBps->store(0, std::memory_order_release);
            std::unique_lock<std::mutex> lock(dlMutex_);
            dlCv_.wait_for(lock, std::chrono::milliseconds(receivedAny ? 150 : (250 * consecutiveErrors)));
        }

        if (wfp) {
            std::fclose(wfp);
            wfp = nullptr;
        }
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
                    if (netState) netState->store(BgNetState::Streaming, std::memory_order_release);
                    if (offset >= totalSize) {
                        reachedEof = true;
                        return false;
                    }
                    return !cache.empty();
                }

                cacheStart = offset;
                cache.assign(resp.body.begin(), resp.body.end());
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

    int readFromSpool(std::uint8_t* buf, int bufSize) {
        if (bufSize <= 0) return 0;
        for (;;) {
            if (isAborted()) return AVERROR_EXIT;

            std::string curPath;
            std::int64_t flushed = 0;
            std::int64_t written = 0;
            std::int64_t tot = -1;
            bool done = false;
            bool failed = false;
            bool exp = false;
            {
                std::unique_lock<std::mutex> lock(dlMutex_);
                if (!spoolMode_) break;
                if (dlTotalSize_ > 0) totalSize = dlTotalSize_;
                tot = dlTotalSize_;
                flushed = dlFlushed_;
                written = dlWritten_;
                done = dlDone_;
                failed = dlFailed_;
                exp = dlUrlExpired_;
                curPath = spoolFilePath_;

                if (tot > 0 && readPos >= tot) return AVERROR_EOF;
                if (done && !failed && readPos >= flushed) return AVERROR_EOF;

                // Wait briefly if readPos is close behind/ahead of full-speed download cursor (<= 512 KiB)
                if (readPos >= flushed && !done && !failed && readPos < written + 512 * 1024) {
                    readerWaitingForSpool_.store(true, std::memory_order_release);
                    dlCv_.wait_for(lock, std::chrono::milliseconds(15));
                    continue;
                }
            }

            // 1. Fast path: already downloaded to SD (.part or promoted .dat)
            if (!curPath.empty() && readPos < flushed) {
                if (!cache.empty()) {
                    cache.clear();
                    cache.shrink_to_fit();
                }
                const std::size_t want = static_cast<std::size_t>(
                    std::min<std::int64_t>(static_cast<std::int64_t>(bufSize), flushed - readPos));
                std::size_t got = 0;
                {
                    std::lock_guard<std::mutex> rl(readFpMutex_);
                    if (readFp_ && readFpPath_ != curPath) {
                        std::fclose(readFp_);
                        readFp_ = nullptr;
                        readFpPath_.clear();
                    }
                    if (!readFp_) {
                        readFp_ = std::fopen(curPath.c_str(), "rb");
                        if (readFp_) {
                            readFpPath_ = curPath;
                            if (readStdioBuf_.size() != 64 * 1024) {
                                readStdioBuf_.resize(64 * 1024);
                            }
                            std::setvbuf(readFp_, readStdioBuf_.data(), _IOFBF, readStdioBuf_.size());
                        }
                    }
                    if (readFp_) {
                        std::clearerr(readFp_);
                        if (std::fseek(readFp_, static_cast<long>(readPos), SEEK_SET) == 0) {
                            got = std::fread(buf, 1, want, readFp_);
                        }
                    }
                }
                if (got > 0) {
                    readPos += static_cast<std::int64_t>(got);
                    return static_cast<int>(got);
                }
                if (failed) {
                    ioError = true;
                    urlExpired = exp;
                    return AVERROR(EIO);
                }
                if (done) return AVERROR_EOF;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }

            if (failed) {
                ioError = true;
                urlExpired = exp;
                return AVERROR(EIO);
            }

            // 2. Far-ahead seek / container trailer probe before full-speed download reaches readPos:
            //    serve via temporary Range window on a pooled handle WITHOUT interrupting dlThread!
            const bool inFarCache = !cache.empty() &&
                readPos >= cacheStart &&
                readPos < cacheStart + static_cast<std::int64_t>(cache.size());
            if (!inFarCache) {
                HttpRequest rreq;
                rreq.method = "GET";
                rreq.url = stream.url;
                rreq.timeoutMs = 12000;
                for (const auto& [k, v] : stream.headers) rreq.headers[k] = v;
                std::int64_t endByte = readPos + static_cast<std::int64_t>(kFarSeekBytes) - 1;
                if (tot > 0 && endByte >= tot) endByte = tot - 1;
                rreq.headers["Range"] = "bytes=" + std::to_string(readPos) + "-" + std::to_string(endByte);

                auto rresp = http->send(rreq);
                if (isAborted()) return AVERROR_EXIT;
                if (rresp.statusCode == 416) return AVERROR_EOF;
                if (rresp.statusCode == 401 || rresp.statusCode == 403 || rresp.statusCode == 410) {
                    urlExpired = true;
                    ioError = true;
                    return AVERROR(EIO);
                }
                if (rresp.error.empty() && rresp.statusCode == 206 && !rresp.body.empty()) {
                    cacheStart = readPos;
                    cache.assign(rresp.body.begin(), rresp.body.end());
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    continue;
                }
            }

            const std::size_t off = static_cast<std::size_t>(readPos - cacheStart);
            const std::size_t avail = cache.size() - off;
            const std::size_t toCopy = std::min<std::size_t>(avail, static_cast<std::size_t>(bufSize));
            if (toCopy == 0) return AVERROR_EOF;
            std::memcpy(buf, cache.data() + off, toCopy);
            readPos += static_cast<std::int64_t>(toCopy);
            return static_cast<int>(toCopy);
        }
        return -1; // Fell back to unspooled mode
    }

    static int readPacket(void* opaque, std::uint8_t* buf, int bufSize) {
        auto* self = static_cast<HttpRangeAvio*>(opaque);
        if (!self || self->isAborted()) return AVERROR_EXIT;
        if (self->spoolMode_) {
            const int spRes = self->readFromSpool(buf, bufSize);
            if (spRes != -1) return spRes;
        }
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
        if (self->spoolMode_) {
            std::lock_guard<std::mutex> lock(self->dlMutex_);
            if (self->dlTotalSize_ > 0) self->totalSize = self->dlTotalSize_;
        }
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
            httpReader->bufferPercent = &bufferPercent_;
            httpReader->retryCount = &retryCount_;
            httpReader->netSpeedKBps = &netSpeedKBps_;
            httpReader->ring = &ring_;

            // Launch full-bandwidth whole-song download (when cache enabled) & warm up initial header
            if (!httpReader->startInitialLoad()) {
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

        // Update live ring buffer percentage only when unspooled (spooler reports whole-song download %)
        if (httpReader && !httpReader->isSpooling()) {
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
