#include "folia/sys/bg_audio_engine.hpp"
#include "folia/beat_tracker.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#if defined(__SWITCH__)
#include <malloc.h>
#include <pthread.h>
#include <switch.h>
#endif

// Single-header lightweight audio decoders (zero FFmpeg bloat!)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#pragma GCC diagnostic ignored "-Wtype-limits"
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_libs/dr_mp3.h"

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#include "dr_libs/dr_flac.h"

#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include "dr_libs/dr_wav.h"

#define STB_VORBIS_NO_PUSHDATA_API
#include "stb/stb_vorbis.c"
#pragma GCC diagnostic pop

namespace folia::sys {
namespace {

// 4 x 4096 stereo int16 frames = 341.3 ms hardware audout cushion (64 KiB total aligned RAM)
constexpr int         kAudOutBufCount = 4;
constexpr std::size_t kAudOutFrames   = 4096; // ~85.3 ms at 48 kHz
constexpr std::size_t kAudOutBytes    = kAudOutFrames * 2 * sizeof(std::int16_t); // 16384 B (exact 0x1000 multiple)

// 256 KiB power-of-two async prefetch ring buffer (absorbs ~6.4s of 320k MP3 / ~2s of FLAC jitter)
// Kept at 256 KiB to leave > 1.5 MiB safety margin inside folia-sys's 3.0 MiB static heap.
constexpr std::size_t kRingCap            = 256 * 1024;
constexpr std::size_t kRingMask           = kRingCap - 1;
constexpr std::size_t kRingKeepBehind     = 32 * 1024;
constexpr std::size_t kRingInitialWarmup  = 24 * 1024;
constexpr std::int64_t kMaxInStreamSkip   = 128 * 1024;

void logAudioDiag(const char* tag, const char* msg) {
    std::FILE* fp = std::fopen("sdmc:/switch/FoliaNX/sys_diag.log", "ab");
    if (!fp) return;
    std::fseek(fp, 0, SEEK_END);
    if (std::ftell(fp) > 32768) {
        std::fclose(fp);
        fp = std::fopen("sdmc:/switch/FoliaNX/sys_diag.log", "wb");
        if (!fp) return;
    }
    std::fprintf(fp, "[audio:%s] %s\n", tag ? tag : "?", msg ? msg : "unknown");
    std::fclose(fp);
}

// Live telemetry pointers shared between AsyncByteStream and BgAudioEngine.
struct StreamTelemetry {
    std::atomic<BgNetState>* netState = nullptr;
    std::atomic<std::uint8_t>* bufferPercent = nullptr;
    std::atomic<std::uint8_t>* retryCount = nullptr;
    std::atomic<std::uint16_t>* netSpeedKBps = nullptr;
};

// Asynchronous single-connection HTTP/HTTPS + buffered local-SD prefetch stream.
// The real-time audio decode thread ONLY reads from the in-RAM 256 KiB ring buffer,
// completely decoupling playback from Wi-Fi RTT, TLS handshakes, and SD card fs IPC stalls.
class AsyncByteStream {
public:
    ~AsyncByteStream() { close(); }

    bool open(
        const StreamInfo& stream,
        const std::shared_ptr<SwitchNativeHttpClient>& http,
        std::atomic<std::uint64_t>* genPtr,
        std::uint64_t myGen,
        std::atomic<bool>* quittingPtr,
        BgStreamCacheOptions cacheOpt,
        StreamTelemetry telemetry) {
        close();

        stream_ = stream;
        http_ = http;
        genPtr_ = genPtr;
        myGen_ = myGen;
        quittingPtr_ = quittingPtr;
        cacheOpt_ = std::move(cacheOpt);
        telemetry_ = telemetry;
        isHttp_ = (stream.url.rfind("http://", 0) == 0 || stream.url.rfind("https://", 0) == 0);
        if (isHttp_ && !http_) return false;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            try {
                if (ring_.size() != kRingCap) {
                    ring_.assign(kRingCap, 0);
                }
            } catch (const std::exception& e) {
                logAudioDiag("ring_alloc", e.what());
                return false;
            } catch (...) {
                logAudioDiag("ring_alloc", "oom");
                return false;
            }
            winStart_ = 0;
            winEnd_ = 0;
            readPos_ = 0;
            totalSize_ = -1;
            eof_ = false;
            reachedContentEnd_ = false;
            ioError_ = false;
            urlExpired_ = false;
            closing_ = false;
            seekRequested_ = false;
            seekTarget_ = 0;
            spoolActive_ = false;
            spoolComplete_ = false;
            spoolCommitted_ = false;
            spoolPath_.clear();
            spoolWritten_ = 0;
            spoolFlushed_ = 0;
            spoolFinalSize_ = 0;
            farStart_ = 0;
            farBuf_.clear();
            consumerWaitingForSpool_.store(false, std::memory_order_release);
            activeFetchGen_.fetch_add(1, std::memory_order_acq_rel);
        }

        if (isHttp_) {
            setNetState(BgNetState::Connecting);
            setBufferPercent(0);
            setRetryCount(0);
            setSpeedKBps(0);
        } else {
            setNetState(cacheOpt_.isCachedLocal ? BgNetState::CachedLocal : BgNetState::LocalFile);
            setBufferPercent(100);
            setRetryCount(0);
            setSpeedKBps(0);
        }

        // Start low-priority producer thread (Horizon priority 50, strictly below audio thread at 32)
#if defined(__SWITCH__)
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 96 * 1024);
        threadStarted_ = (pthread_create(&thread_, &attr, &AsyncByteStream::producerEntry, this) == 0);
        pthread_attr_destroy(&attr);
        if (!threadStarted_) return false;
#else
        thread_ = std::thread(&AsyncByteStream::producerMain, this);
        threadStarted_ = true;
#endif

        // Wait for initial header/frame warmup (24 KiB or EOF) before handing to decoder
        std::unique_lock<std::mutex> lock(mutex_);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(14);
        while (!aborted() && !closing_) {
            if (winEnd_ >= static_cast<std::int64_t>(kRingInitialWarmup) || (eof_ && winEnd_ > 0)) {
                return true;
            }
            if (ioError_ || (eof_ && winEnd_ == 0)) {
                lock.unlock();
                close();
                return false;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                const bool haveEnough = (winEnd_ >= 4096);
                if (!haveEnough) {
                    ioError_ = true;
                    setNetState(BgNetState::NetError);
                    lock.unlock();
                    close();
                }
                return haveEnough;
            }
            dataCv_.wait_for(lock, std::chrono::milliseconds(40));
        }
        lock.unlock();
        close();
        return false;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closing_ = true;
            activeFetchGen_.fetch_add(1, std::memory_order_acq_rel);
        }
        spaceCv_.notify_all();
        dataCv_.notify_all();

        if (threadStarted_) {
#if defined(__SWITCH__)
            pthread_join(thread_, nullptr);
#else
            if (thread_.joinable()) thread_.join();
#endif
            threadStarted_ = false;
        }

        // Consumer reader handle & producer writer handle are both safe to finalize now
        {
            std::lock_guard<std::mutex> rl(spoolReadMutex_);
            if (spoolReadFp_) {
                std::fclose(spoolReadFp_);
                spoolReadFp_ = nullptr;
            }
            spoolReadPath_.clear();
            spoolReadStdioBuf_.clear();
            spoolReadStdioBuf_.shrink_to_fit();
        }

        std::string spPath;
        bool spComplete = false;
        bool spCommitted = false;
        std::int64_t spFinalSz = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            spPath = std::move(spoolPath_);
            spComplete = spoolComplete_;
            spCommitted = spoolCommitted_;
            spFinalSz = spoolFinalSize_;
            spoolPath_.clear();
            spoolActive_ = false;
            spoolComplete_ = false;
            spoolCommitted_ = false;
            spoolWritten_ = 0;
            spoolFlushed_ = 0;
            spoolFinalSize_ = 0;
            farStart_ = 0;
            farBuf_.clear();
            farBuf_.shrink_to_fit();
            ring_.clear();
            ring_.shrink_to_fit();
            winStart_ = winEnd_ = readPos_ = 0;
            totalSize_ = -1;
            eof_ = false;
            reachedContentEnd_ = false;
            seekRequested_ = false;
        }

        // Commit or discard remaining .part file if not already promoted mid-song
        if (!spCommitted && !spPath.empty() && cacheOpt_.cache) {
            if (spComplete && spFinalSz > 0) {
                cacheOpt_.cache->commitPartFile(
                    cacheOpt_.cacheKey, spPath, static_cast<std::uint64_t>(spFinalSz));
            } else {
                cacheOpt_.cache->abortPartFile(spPath);
            }
        }
    }

    bool aborted() const {
        if (quittingPtr_ && quittingPtr_->load(std::memory_order_acquire)) return true;
        if (genPtr_ && genPtr_->load(std::memory_order_acquire) != myGen_) return true;
        return false;
    }

    bool hadIoError() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ioError_;
    }

    bool hadUrlExpired() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return urlExpired_;
    }

    bool reachedContentEnd() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return reachedContentEnd_;
    }

    bool isFullySpooled() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return spoolActive_ && spoolComplete_ && !spoolPath_.empty();
    }

    std::size_t read(void* dst, std::size_t bytes) {
        if (!dst || bytes == 0 || aborted()) return 0;
        auto* out = static_cast<std::uint8_t*>(dst);
        std::size_t totalRead = 0;

        std::unique_lock<std::mutex> lock(mutex_);
        while (totalRead < bytes && !aborted() && !closing_) {
            if (totalSize_ >= 0 && readPos_ >= totalSize_) break;

            // 1. Fast path: hit inside 256 KiB in-RAM ring buffer (zero SD I/O)
            if (readPos_ >= winStart_ && readPos_ < winEnd_) {
                const std::size_t avail = static_cast<std::size_t>(winEnd_ - readPos_);
                const std::size_t n = std::min(bytes - totalRead, avail);
                copyFromRingLocked(readPos_, out + totalRead, n);
                readPos_ += static_cast<std::int64_t>(n);
                totalRead += n;
                trimBehindLocked();
                updateBufferPercentLocked();
                spaceCv_.notify_one();
                continue;
            }

            // 2. Local spool-to-SD / committed .dat path: read already-flushed bytes without blocking producer
            if (spoolActive_ && !spoolPath_.empty() && readPos_ >= 0 && readPos_ < spoolFlushed_) {
                if (!farBuf_.empty()) {
                    farBuf_.clear();
                    farBuf_.shrink_to_fit();
                }
                const std::string spPath = spoolPath_;
                const std::int64_t pos = readPos_;
                const std::size_t avail = static_cast<std::size_t>(spoolFlushed_ - pos);
                const std::size_t want = std::min(bytes - totalRead, avail);
                lock.unlock();

                std::size_t got = 0;
                {
                    std::lock_guard<std::mutex> rl(spoolReadMutex_);
                    if (spoolReadFp_ && spoolReadPath_ != spPath) {
                        std::fclose(spoolReadFp_);
                        spoolReadFp_ = nullptr;
                        spoolReadPath_.clear();
                    }
                    if (!spoolReadFp_) {
                        spoolReadFp_ = std::fopen(spPath.c_str(), "rb");
                        if (spoolReadFp_) {
                            spoolReadPath_ = spPath;
                            if (spoolReadStdioBuf_.size() != 32 * 1024) {
                                spoolReadStdioBuf_.resize(32 * 1024);
                            }
                            std::setvbuf(spoolReadFp_, spoolReadStdioBuf_.data(), _IOFBF, spoolReadStdioBuf_.size());
                        }
                    }
                    if (spoolReadFp_) {
                        std::clearerr(spoolReadFp_);
                        if (std::fseek(spoolReadFp_, static_cast<long>(pos), SEEK_SET) == 0) {
                            got = std::fread(out + totalRead, 1, want, spoolReadFp_);
                        }
                    }
                }

                lock.lock();
                if (closing_ || aborted()) break;
                if (readPos_ != pos) continue; // Concurrent seek moved cursor
                if (got > 0) {
                    readPos_ += static_cast<std::int64_t>(got);
                    totalRead += got;
                    updateBufferPercentLocked();
                    continue;
                }
                if (eof_ || ioError_) break;
                consumerWaitingForSpool_.store(true, std::memory_order_release);
                dataCv_.wait_for(lock, std::chrono::milliseconds(15));
                continue;
            }

            // 3. Spool download in flight: wait briefly if nearby (<= 512 KiB), or serve far-ahead seek via
            //    a separate 64 KiB Range window WITHOUT interrupting the background 0->EOF full-song download!
            if (spoolActive_ && !spoolComplete_) {
                if (readPos_ < spoolWritten_ + 512 * 1024) {
                    consumerWaitingForSpool_.store(true, std::memory_order_release);
                    dataCv_.wait_for(lock, std::chrono::milliseconds(15));
                    continue;
                }
                if (!farBuf_.empty() && readPos_ >= farStart_ &&
                    readPos_ < farStart_ + static_cast<std::int64_t>(farBuf_.size())) {
                    const std::size_t offInFar = static_cast<std::size_t>(readPos_ - farStart_);
                    const std::size_t avail = farBuf_.size() - offInFar;
                    const std::size_t n = std::min(bytes - totalRead, avail);
                    std::memcpy(out + totalRead, farBuf_.data() + offInFar, n);
                    readPos_ += static_cast<std::int64_t>(n);
                    totalRead += n;
                    continue;
                }
                const std::int64_t fetchPos = readPos_;
                const std::int64_t totSz = totalSize_;
                lock.unlock();

                constexpr std::int64_t kFarChunk = 64 * 1024;
                std::int64_t endByte = fetchPos + kFarChunk - 1;
                if (totSz > 0 && endByte >= totSz) endByte = totSz - 1;

                HttpRequest rreq;
                rreq.method = "GET";
                rreq.url = stream_.url;
                rreq.timeoutMs = 10000;
                for (const auto& h : stream_.headers) rreq.headers[h.first] = h.second;
                rreq.headers["Range"] = "bytes=" + std::to_string(fetchPos) + "-" + std::to_string(endByte);
                HttpResponse rresp = http_->send(rreq);

                lock.lock();
                if (closing_ || aborted()) break;
                if (readPos_ != fetchPos) continue;
                if (rresp.error.empty() && rresp.statusCode == 206 && !rresp.body.empty()) {
                    farStart_ = fetchPos;
                    farBuf_.assign(rresp.body.begin(), rresp.body.end());
                    continue;
                }
                if (rresp.statusCode == 401 || rresp.statusCode == 403 || rresp.statusCode == 410) {
                    urlExpired_ = true;
                    ioError_ = true;
                    break;
                }
                if (rresp.statusCode == 416 && totSz < 0) {
                    break;
                }
                dataCv_.wait_for(lock, std::chrono::milliseconds(25));
                continue;
            }

            if (!spoolActive_ && readPos_ < winStart_) {
                // Defensive re-sync if consumer ever fell behind unspooled RAM ring tail
                requestSeekLocked(readPos_);
            }

            if (eof_ || ioError_) break;
            if (isHttp_ && telemetry_.netState) {
                const BgNetState cur = telemetry_.netState->load(std::memory_order_acquire);
                if (cur == BgNetState::Streaming) {
                    setNetState(BgNetState::Buffering);
                }
            }
            updateBufferPercentLocked();
            dataCv_.wait_for(lock, std::chrono::milliseconds(25));
        }
        return totalRead;
    }

    bool seek(std::int64_t offset, int origin) {
        if (aborted()) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        if (closing_) return false;

        std::int64_t next = readPos_;
        if (origin == SEEK_SET) {
            next = offset;
        } else if (origin == SEEK_CUR) {
            next = readPos_ + offset;
        } else if (origin == SEEK_END) {
            // Allow SEEK_END for local files or any active spooled stream with known Content-Length
            const bool localRandomAccess = (!isHttp_) || (spoolActive_ && totalSize_ > 0);
            if (!localRandomAccess || totalSize_ < 0) return false;
            next = totalSize_ + offset;
        } else {
            return false;
        }

        if (next < 0) next = 0;
        if (totalSize_ >= 0 && next > totalSize_) next = totalSize_;

        // Case 1: Instant zero-latency in-RAM hit inside cached ring window
        if (next >= winStart_ && next <= winEnd_) {
            readPos_ = next;
            spaceCv_.notify_one();
            return true;
        }

        // Case 2: Active or completed full-song SD spool — NEVER abort the background 0->EOF cache download!
        // Nearby seeks hit RAM/SD or wait <100ms for full-speed spool; far-ahead seeks use `farBuf_` seamlessly.
        if (spoolActive_ && !spoolPath_.empty()) {
            readPos_ = next;
            if (!spoolComplete_ && next > spoolFlushed_ && (next - spoolWritten_) <= 512 * 1024) {
                consumerWaitingForSpool_.store(true, std::memory_order_release);
            }
            updateBufferPercentLocked();
            dataCv_.notify_all();
            return true;
        }

        // Case 3: Small forward skip in unspooled ring (<= 128 KiB)
        if (!spoolActive_ && next > winEnd_ && (next - winEnd_) <= kMaxInStreamSkip && !eof_ && !ioError_) {
            readPos_ = next;
            trimBehindLocked();
            spaceCv_.notify_one();
            return true;
        }

        // Case 4: Unspooled far out-of-window scrub (only used when disk cache is explicitly turned off: limitMb == 0)
        requestSeekLocked(next);
        return true;
    }

    std::int64_t tell() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return readPos_;
    }

    std::int64_t totalSize() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return totalSize_;
    }

    bool isHttp() const { return isHttp_; }
    const std::string& url() const { return stream_.url; }

    std::size_t peekHeader(std::uint8_t* dst, std::size_t maxBytes) {
        if (!seek(0, SEEK_SET)) return 0;
        const std::size_t n = read(dst, maxBytes);
        seek(0, SEEK_SET);
        return n;
    }

private:
#if defined(__SWITCH__)
    static void* producerEntry(void* arg) {
        // Priority 44 (standard app priority, strictly below real-time audio decode at 32) maximizes Wi-Fi recv throughput!
        svcSetThreadPriority(CUR_THREAD_HANDLE, 44);
        static_cast<AsyncByteStream*>(arg)->producerMain();
        return nullptr;
    }
#endif

    void setNetState(BgNetState st) {
        if (telemetry_.netState) telemetry_.netState->store(st, std::memory_order_release);
    }
    void setBufferPercent(std::uint8_t pct) {
        if (telemetry_.bufferPercent) telemetry_.bufferPercent->store(pct, std::memory_order_release);
    }
    void setRetryCount(std::uint8_t c) {
        if (telemetry_.retryCount) telemetry_.retryCount->store(c, std::memory_order_release);
    }
    void setSpeedKBps(std::uint16_t kb) {
        if (telemetry_.netSpeedKBps) telemetry_.netSpeedKBps->store(kb, std::memory_order_release);
    }

    void updateBufferPercentLocked() {
        if (!isHttp_) {
            setBufferPercent(100);
            return;
        }
        if (eof_ || (spoolActive_ && spoolComplete_)) {
            setBufferPercent(100);
            return;
        }
        if (spoolActive_ && totalSize_ > 0) {
            const int pct = std::clamp<int>(static_cast<int>((spoolWritten_ * 100) / totalSize_), 0, 99);
            setBufferPercent(static_cast<std::uint8_t>(pct));
            return;
        }
        const std::int64_t availEnd = spoolActive_ ? std::max(winEnd_, spoolFlushed_) : winEnd_;
        const std::int64_t ahead = std::max<std::int64_t>(0, availEnd - readPos_);
        constexpr std::int64_t kMaxAhead = static_cast<std::int64_t>(kRingCap - kRingKeepBehind);
        const int pct = std::clamp<int>(static_cast<int>((ahead * 100) / kMaxAhead), 0, 100);
        setBufferPercent(static_cast<std::uint8_t>(pct));
    }

    void trimBehindLocked() {
        const std::int64_t keepFrom = std::max<std::int64_t>(0, readPos_ - static_cast<std::int64_t>(kRingKeepBehind));
        if (keepFrom > winStart_) {
            winStart_ = std::min(keepFrom, winEnd_);
        }
    }

    void requestSeekLocked(std::int64_t target) {
        readPos_ = target;
        winStart_ = target;
        winEnd_ = target;
        eof_ = false;
        reachedContentEnd_ = false;
        ioError_ = false;
        seekTarget_ = target;
        seekRequested_ = true;
        activeFetchGen_.fetch_add(1, std::memory_order_acq_rel);
        updateBufferPercentLocked();
        spaceCv_.notify_all();
        dataCv_.notify_all();
    }

    void copyFromRingLocked(std::int64_t streamOff, std::uint8_t* dst, std::size_t n) const {
        const std::size_t startIdx = static_cast<std::size_t>(streamOff) & kRingMask;
        const std::size_t first = std::min(n, kRingCap - startIdx);
        std::memcpy(dst, ring_.data() + startIdx, first);
        if (n > first) {
            std::memcpy(dst + first, ring_.data(), n - first);
        }
    }

    void copyToRingLocked(std::int64_t streamOff, const std::uint8_t* src, std::size_t n) {
        const std::size_t startIdx = static_cast<std::size_t>(streamOff) & kRingMask;
        const std::size_t first = std::min(n, kRingCap - startIdx);
        std::memcpy(ring_.data() + startIdx, src, first);
        if (n > first) {
            std::memcpy(ring_.data(), src + first, n - first);
        }
    }

    // Push incoming bytes from producer into ring buffer with smooth back-pressure.
    // Returns false if fetch was cancelled by seek / track switch / shutdown.
    bool pushProducedBytes(const std::uint8_t* data, std::size_t sz, std::uint64_t myFetchGen) {
        std::size_t off = 0;
        while (off < sz) {
            std::unique_lock<std::mutex> lock(mutex_);
            if (closing_ || aborted() || seekRequested_ ||
                activeFetchGen_.load(std::memory_order_acquire) != myFetchGen) {
                return false;
            }
            trimBehindLocked();

            // Discard skipped bytes immediately if consumer did an in-stream forward skip
            const std::int64_t keepFrom = std::max<std::int64_t>(0, readPos_ - static_cast<std::int64_t>(kRingKeepBehind));
            if (winEnd_ < keepFrom) {
                const std::size_t skip = static_cast<std::size_t>(
                    std::min<std::int64_t>(static_cast<std::int64_t>(sz - off), keepFrom - winEnd_));
                winEnd_ += static_cast<std::int64_t>(skip);
                winStart_ = winEnd_;
                off += skip;
                continue;
            }

            const std::size_t used = static_cast<std::size_t>(winEnd_ - winStart_);
            const std::size_t freeSpace = (kRingCap > used) ? (kRingCap - used) : 0;
            if (freeSpace == 0) {
                spaceCv_.wait_for(lock, std::chrono::milliseconds(40));
                continue;
            }

            const std::size_t chunk = std::min(sz - off, freeSpace);
            copyToRingLocked(winEnd_, data + off, chunk);
            winEnd_ += static_cast<std::int64_t>(chunk);
            off += chunk;
            trimBehindLocked();
            updateBufferPercentLocked();
            if (isHttp_ && (winEnd_ - readPos_) >= static_cast<std::int64_t>(kRingInitialWarmup)) {
                setNetState(BgNetState::Streaming);
            }
            dataCv_.notify_all();
        }
        return true;
    }

    void producerMain() {
        try {
            if (!isHttp_) {
                producerLocal();
            } else {
                producerHttp();
            }
        } catch (const std::exception& e) {
            logAudioDiag("producer", e.what());
            std::lock_guard<std::mutex> lock(mutex_);
            ioError_ = true;
            dataCv_.notify_all();
        } catch (...) {
            logAudioDiag("producer", "unknown exception");
            std::lock_guard<std::mutex> lock(mutex_);
            ioError_ = true;
            dataCv_.notify_all();
        }
    }

    void producerLocal() {
        std::FILE* fp = std::fopen(stream_.url.c_str(), "rb");
        if (!fp) {
            std::lock_guard<std::mutex> lock(mutex_);
            ioError_ = true;
            dataCv_.notify_all();
            return;
        }

        // 32 KiB stdio read buffer cuts Switch SD card fs IPC overhead without spiking heap
        std::vector<char> stdioBuf(32 * 1024);
        std::setvbuf(fp, stdioBuf.data(), _IOFBF, stdioBuf.size());

        std::fseek(fp, 0, SEEK_END);
        const long sz = std::ftell(fp);
        std::fseek(fp, 0, SEEK_SET);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            totalSize_ = (sz > 0) ? static_cast<std::int64_t>(sz) : -1;
        }

        std::vector<std::uint8_t> tmp(16 * 1024);
        std::uint64_t myFetchGen = activeFetchGen_.load(std::memory_order_acquire);

        while (!aborted()) {
            bool needSeek = false;
            std::int64_t target = 0;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (closing_) break;
                if (seekRequested_) {
                    needSeek = true;
                    target = seekTarget_;
                    seekRequested_ = false;
                    myFetchGen = activeFetchGen_.load(std::memory_order_acquire);
                } else if (eof_) {
                    spaceCv_.wait_for(lock, std::chrono::milliseconds(60));
                    continue;
                }
            }

            if (needSeek) {
                if (std::fseek(fp, static_cast<long>(target), SEEK_SET) != 0) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    ioError_ = true;
                    dataCv_.notify_all();
                    break;
                }
            }

            const std::size_t got = std::fread(tmp.data(), 1, tmp.size(), fp);
            if (got == 0) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!seekRequested_) {
                    eof_ = true;
                    reachedContentEnd_ = true;
                    dataCv_.notify_all();
                }
                continue;
            }
            pushProducedBytes(tmp.data(), got, myFetchGen);
        }

        std::fclose(fp);
    }

    void producerHttp() {
        std::int64_t curOffset = 0;
        int consecutiveErrors = 0;

        // Full-speed spool-to-SD writer: eliminates 256 KiB TCP back-pressure against CDNs!
        // While spooling, the producer downloads the entire song at full Wi-Fi speed (2-4s) and closes
        // the network socket; close() atomically commits .part -> .dat once consumer handles close.
        std::FILE* cacheFp = nullptr;
        std::string cachePartPath;
        std::vector<char> cacheStdioBuf;
        std::int64_t cacheWritten = 0;
        std::int64_t cacheFlushed = 0;
        bool cacheDisabled = !(cacheOpt_.cache && !cacheOpt_.cacheKey.empty() && cacheOpt_.cache->limitMb() > 0);
        bool spoolFinalized = false;

        auto abortCacheRecording = [&]() {
            if (cacheFp) {
                std::fclose(cacheFp);
                cacheFp = nullptr;
            }
            cacheStdioBuf.clear();
            cacheStdioBuf.shrink_to_fit();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                spoolActive_ = false;
                spoolComplete_ = false;
                spoolWritten_ = 0;
                spoolFlushed_ = 0;
                spoolFinalSize_ = 0;
                // Keep spoolPath_ intact so close() removes the .part file safely AFTER spoolReadFp_ closes!
            }
            cachePartPath.clear();
            cacheWritten = 0;
            cacheFlushed = 0;
            cacheDisabled = true;
        };

        auto ensureCacheOpenAtZero = [&](std::int64_t knownTotal) {
            if (cacheDisabled || cacheFp || spoolFinalized || curOffset != 0) return;
            const std::uint32_t limMb = cacheOpt_.cache->limitMb();
            if (limMb < AudioCacheManager::kUnlimitedLimitMb) {
                const std::uint64_t limitBytes = static_cast<std::uint64_t>(limMb) * 1024ULL * 1024ULL;
                if (knownTotal > 0 && static_cast<std::uint64_t>(knownTotal) > limitBytes) {
                    cacheDisabled = true;
                    return;
                }
            }
            cachePartPath = cacheOpt_.cache->beginPartPath(cacheOpt_.cacheKey);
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
            cacheStdioBuf.resize(128 * 1024); // 128 KiB SD write buffer prevents fsdev stalls inside TLS recv
            std::setvbuf(cacheFp, cacheStdioBuf.data(), _IOFBF, cacheStdioBuf.size());
            cacheWritten = 0;
            cacheFlushed = 0;
            // Caller already holds mutex_ when invoked from onHeaders
            spoolPath_ = cachePartPath;
            spoolActive_ = true;
            spoolComplete_ = false;
            spoolCommitted_ = false;
            spoolWritten_ = 0;
            spoolFlushed_ = 0;
            spoolFinalSize_ = 0;
        };

        auto flushSpoolNow = [&]() {
            if (!cacheFp) return;
            if (cacheFlushed < cacheWritten) {
                std::fflush(cacheFp);
                cacheFlushed = cacheWritten;
            }
        };

        // Closes writer handle and immediately promotes .part -> .dat mid-song so the track is permanently
        // cached on SD card the exact second the full-bandwidth download finishes!
        // IMPORTANT: Must be called WITHOUT holding `mutex_` to preserve lock order (`spoolReadMutex_` -> `mutex_`).
        auto finishAndCommitSpool = [&](std::int64_t expectedTotal) {
            if (!cacheFp || spoolFinalized) return;
            flushSpoolNow();
            std::fclose(cacheFp);
            cacheFp = nullptr;
            cacheStdioBuf.clear();
            cacheStdioBuf.shrink_to_fit();
            spoolFinalized = true;

            const bool validFull = (expectedTotal > 0 && cacheWritten == expectedTotal) ||
                                   (expectedTotal <= 0 && cacheWritten >= 2048);
            std::string newCommittedPath;
            bool committedNow = false;
            if (validFull && cacheOpt_.cache && !cachePartPath.empty()) {
                std::lock_guard<std::mutex> rl(spoolReadMutex_);
                if (spoolReadFp_) {
                    std::fclose(spoolReadFp_);
                    spoolReadFp_ = nullptr;
                }
                spoolReadPath_.clear();
                if (cacheOpt_.cache->commitPartFile(
                        cacheOpt_.cacheKey, cachePartPath, static_cast<std::uint64_t>(cacheWritten))) {
                    newCommittedPath = cacheOpt_.cache->committedPath(cacheOpt_.cacheKey);
                    committedNow = !newCommittedPath.empty();
                }
            }

            std::lock_guard<std::mutex> lock(mutex_);
            spoolFlushed_ = cacheWritten;
            spoolWritten_ = cacheWritten;
            spoolComplete_ = validFull;
            spoolFinalSize_ = validFull ? cacheWritten : 0;
            if (committedNow) {
                spoolPath_ = std::move(newCommittedPath);
                spoolCommitted_ = true;
                farBuf_.clear();
                farBuf_.shrink_to_fit();
            }
        };

        auto speedWindowStart = std::chrono::steady_clock::now();
        std::uint64_t speedWindowBytes = 0;

        while (!aborted()) {
            std::uint64_t myFetchGen = 0;
            bool silentResume = false;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (closing_) break;
                if (seekRequested_) {
                    curOffset = seekTarget_;
                    seekRequested_ = false;
                    consecutiveErrors = 0;
                    setRetryCount(0);
                    if (cacheFp && curOffset != cacheWritten) {
                        lock.unlock();
                        abortCacheRecording();
                        lock.lock();
                        if (closing_) break;
                    } else if (!cacheFp && curOffset > 0) {
                        cacheDisabled = true;
                    }
                } else if (eof_ || ioError_) {
                    setSpeedKBps(0);
                    spaceCv_.wait_for(lock, std::chrono::milliseconds(60));
                    continue;
                } else {
                    curOffset = (spoolActive_ && cacheFp) ? cacheWritten : winEnd_;
                }
                myFetchGen = activeFetchGen_.load(std::memory_order_acquire);
                if (totalSize_ >= 0 && curOffset >= totalSize_) {
                    const std::int64_t finalTot = totalSize_;
                    if (cacheFp) {
                        lock.unlock();
                        finishAndCommitSpool(finalTot);
                        lock.lock();
                    }
                    eof_ = true;
                    reachedContentEnd_ = true;
                    updateBufferPercentLocked();
                    setSpeedKBps(0);
                    setNetState(spoolCommitted_ ? BgNetState::CachedLocal : BgNetState::Streaming);
                    dataCv_.notify_all();
                    continue;
                }
                const std::int64_t availEnd = spoolActive_ ? std::max(winEnd_, spoolFlushed_) : winEnd_;
                const std::int64_t ahead = availEnd - readPos_;
                silentResume = (curOffset > 0 && ahead >= 16 * 1024 && consecutiveErrors == 0);
            }

            if (consecutiveErrors > 0) {
                setNetState(BgNetState::Reconnecting);
                setRetryCount(static_cast<std::uint8_t>(std::min(consecutiveErrors, 9)));
            } else if (curOffset == 0) {
                setNetState(BgNetState::Connecting);
            } else if (!silentResume) {
                setNetState(BgNetState::Buffering);
            }

            // Single continuous open-ended GET (`Range: bytes=<curOffset>-`)
            HttpRequest req;
            req.method = "GET";
            req.url = stream_.url;
            req.timeoutMs = 12000;
            req.headers["Range"] = "bytes=" + std::to_string(curOffset) + "-";
            for (const auto& h : stream_.headers) {
                req.headers[h.first] = h.second;
            }

            bool headerAccepted = false;
            bool receivedAny = false;
            bool hitUrlExpired = false;
            bool hitRangeEof = false;
            std::int64_t expectedStreamEnd = -1;
            std::int64_t streamCursor = curOffset;
            std::int64_t skipPrefixRemaining = 0;

            auto isFetchAborted = [this, myFetchGen]() -> bool {
                return closing_ || aborted() || seekRequested_ ||
                       activeFetchGen_.load(std::memory_order_acquire) != myFetchGen;
            };

            auto resp = http_->streamGetWithMeta(
                req,
                [&](int statusCode, std::int64_t contentLen, std::int64_t totalRangeSz) -> bool {
                    if (isFetchAborted()) return false;
                    if (statusCode == 401 || statusCode == 403 || statusCode == 410) {
                        hitUrlExpired = true;
                        char dbg[96];
                        std::snprintf(dbg, sizeof(dbg), "http=%d off=%lld", statusCode, static_cast<long long>(curOffset));
                        logAudioDiag("url_expired", dbg);
                        return false;
                    }
                    if (statusCode == 416 && curOffset > 0) {
                        hitRangeEof = true;
                        return false;
                    }
                    if (statusCode == 206) {
                        headerAccepted = true;
                        std::lock_guard<std::mutex> lock(mutex_);
                        if (totalRangeSz > 0) {
                            totalSize_ = totalRangeSz;
                            expectedStreamEnd = totalRangeSz;
                        } else if (contentLen > 0) {
                            expectedStreamEnd = curOffset + contentLen;
                            if (totalSize_ < 0) totalSize_ = expectedStreamEnd;
                        }
                        if (curOffset == 0 && !cacheDisabled) {
                            ensureCacheOpenAtZero(totalSize_);
                        }
                        if (!silentResume) setNetState(BgNetState::Buffering);
                        return true;
                    }
                    if (statusCode == 200) {
                        if (curOffset == 0) {
                            headerAccepted = true;
                            std::lock_guard<std::mutex> lock(mutex_);
                            if (contentLen > 0) {
                                totalSize_ = contentLen;
                                expectedStreamEnd = contentLen;
                            }
                            if (!cacheDisabled) {
                                ensureCacheOpenAtZero(totalSize_);
                            }
                            setNetState(BgNetState::Buffering);
                            return true;
                        }
                        // Fallback for servers that ignore Range (e.g. Navidrome transcoded streams): skip prefix bytes!
                        if (curOffset <= 12 * 1024 * 1024) {
                            headerAccepted = true;
                            skipPrefixRemaining = curOffset;
                            streamCursor = 0;
                            std::lock_guard<std::mutex> lock(mutex_);
                            if (contentLen > 0) {
                                totalSize_ = contentLen;
                                expectedStreamEnd = contentLen;
                            }
                            if (!silentResume) setNetState(BgNetState::Buffering);
                            return true;
                        }
                    }
                    char dbg[96];
                    std::snprintf(dbg, sizeof(dbg), "unexpected http=%d off=%lld", statusCode, static_cast<long long>(curOffset));
                    logAudioDiag("http_status", dbg);
                    return false;
                },
                [&](const std::uint8_t* data, std::size_t sz) -> bool {
                    if (isFetchAborted()) return false;
                    if (sz == 0) return true;

                    if (skipPrefixRemaining > 0) {
                        const std::size_t drop = static_cast<std::size_t>(
                            std::min<std::int64_t>(static_cast<std::int64_t>(sz), skipPrefixRemaining));
                        data += drop;
                        sz -= drop;
                        skipPrefixRemaining -= static_cast<std::int64_t>(drop);
                        streamCursor += static_cast<std::int64_t>(drop);
                        if (sz == 0) return !isFetchAborted();
                    }

                    receivedAny = true;
                    if (consecutiveErrors > 0) {
                        consecutiveErrors = 0;
                        setRetryCount(0);
                    }
                    speedWindowBytes += sz;
                    const auto now = std::chrono::steady_clock::now();
                    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - speedWindowStart).count();
                    if (elapsedMs >= 600) {
                        const double kbps = (static_cast<double>(speedWindowBytes) / 1024.0) /
                                            (static_cast<double>(elapsedMs) / 1000.0);
                        setSpeedKBps(static_cast<std::uint16_t>(std::clamp(kbps, 0.0, 65535.0)));
                        speedWindowStart = now;
                        speedWindowBytes = 0;
                    }

                    // Mode A: Full-speed Spool-to-SD (NEVER stalls TCP socket on 256 KiB RAM ring full!)
                    if (cacheFp && streamCursor == cacheWritten) {
                        const std::size_t wr = std::fwrite(data, 1, sz, cacheFp);
                        if (wr == sz) {
                            cacheWritten += static_cast<std::int64_t>(sz);
                            const bool needFlush =
                                (cacheWritten <= 64 * 1024) ||
                                ((cacheWritten - cacheFlushed) >= 256 * 1024) ||
                                consumerWaitingForSpool_.exchange(false, std::memory_order_acq_rel);
                            if (needFlush) {
                                flushSpoolNow();
                            }
                            {
                                std::lock_guard<std::mutex> lock(mutex_);
                                if (closing_ || aborted() || seekRequested_ ||
                                    activeFetchGen_.load(std::memory_order_acquire) != myFetchGen) {
                                    return false;
                                }
                                spoolWritten_ = cacheWritten;
                                spoolFlushed_ = cacheFlushed;
                                // Opportunistically fill RAM ring while space exists (no blocking!)
                                trimBehindLocked();
                                if (winEnd_ == streamCursor) {
                                    const std::size_t used = static_cast<std::size_t>(winEnd_ - winStart_);
                                    if (used + sz <= kRingCap) {
                                        copyToRingLocked(winEnd_, data, sz);
                                        winEnd_ += static_cast<std::int64_t>(sz);
                                    }
                                }
                                updateBufferPercentLocked();
                                const std::int64_t availEnd = std::max(winEnd_, spoolFlushed_);
                                if ((availEnd - readPos_) >= static_cast<std::int64_t>(kRingInitialWarmup)) {
                                    setNetState(BgNetState::Streaming);
                                }
                                dataCv_.notify_all();
                            }
                            streamCursor += static_cast<std::int64_t>(sz);
                            return true;
                        } else {
                            // SD write failed (e.g. card full) -> fall back seamlessly to RAM ring Mode B
                            abortCacheRecording();
                        }
                    }

                    // Mode B: Unspooled RAM ring streaming with smooth back-pressure
                    streamCursor += static_cast<std::int64_t>(sz);
                    return pushProducedBytes(data, sz, myFetchGen);
                },
                isFetchAborted);

            if (aborted()) break;

            // Flush any tail bytes written to spool before inspecting end state
            if (cacheFp) {
                flushSpoolNow();
            }

            bool shouldBackoff = false;
            int backoffMs = 150;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (closing_) break;
                if (spoolActive_ && cacheFp) {
                    spoolWritten_ = cacheWritten;
                    spoolFlushed_ = cacheFlushed;
                    dataCv_.notify_all();
                }
                if (seekRequested_ || activeFetchGen_.load(std::memory_order_acquire) != myFetchGen) {
                    continue; // Seek immediately restarts at new target
                }

                const std::int64_t downloadedEnd = (spoolActive_ && cacheFp) ? cacheWritten : winEnd_;
                const bool reachedEnd =
                    hitRangeEof ||
                    (totalSize_ > 0 && downloadedEnd >= totalSize_) ||
                    (expectedStreamEnd > 0 && downloadedEnd >= expectedStreamEnd) ||
                    (headerAccepted && receivedAny && totalSize_ < 0 && resp.error.empty());

                if (reachedEnd) {
                    if (hitRangeEof && totalSize_ < 0) totalSize_ = curOffset;
                    const std::int64_t finalSz = (totalSize_ > 0) ? totalSize_ : downloadedEnd;
                    if (cacheFp) {
                        lock.unlock();
                        finishAndCommitSpool(finalSz);
                        lock.lock();
                    }
                    eof_ = true;
                    reachedContentEnd_ = true;
                    updateBufferPercentLocked();
                    setSpeedKBps(0);
                    setNetState(spoolCommitted_ ? BgNetState::CachedLocal : BgNetState::Streaming);
                    dataCv_.notify_all();
                    continue;
                }

                if (hitUrlExpired) {
                    urlExpired_ = true;
                    ioError_ = true;
                    setSpeedKBps(0);
                    setNetState(BgNetState::NetError);
                    dataCv_.notify_all();
                    lock.unlock();
                    abortCacheRecording();
                    continue;
                }

                // Premature CDN drop (idle timeout, Wi-Fi blip, sleep/wake): resume seamlessly from downloadedEnd!
                const std::int64_t availEnd = spoolActive_ ? std::max(winEnd_, spoolFlushed_) : winEnd_;
                const std::int64_t ahead = availEnd - readPos_;
                if (receivedAny) {
                    // Made real forward progress -> silent reconnect when buffer is healthy!
                    consecutiveErrors = 0;
                    setRetryCount(0);
                    setSpeedKBps(0);
                    if (ahead < 16 * 1024) {
                        setNetState(BgNetState::Reconnecting);
                    }
                    backoffMs = 150;
                    shouldBackoff = true;
                } else {
                    ++consecutiveErrors;
                    setRetryCount(static_cast<std::uint8_t>(std::min(consecutiveErrors, 9)));
                    setSpeedKBps(0);
                    if (consecutiveErrors > 4) {
                        char dbg[160];
                        std::snprintf(dbg, sizeof(dbg), "drop off=%lld err=%s",
                                      static_cast<long long>(curOffset), resp.error.c_str());
                        logAudioDiag("producer_ioerr", dbg);
                        ioError_ = true;
                        setNetState(BgNetState::NetError);
                        dataCv_.notify_all();
                        lock.unlock();
                        abortCacheRecording();
                        continue;
                    }
                    if (ahead < 16 * 1024 || consecutiveErrors >= 2) {
                        setNetState(BgNetState::Reconnecting);
                    }
                    backoffMs = 250 * consecutiveErrors;
                    shouldBackoff = true;
                }
            }

            if (shouldBackoff) {
                std::unique_lock<std::mutex> lock(mutex_);
                spaceCv_.wait_for(lock, std::chrono::milliseconds(backoffMs));
            }
        }

        if (cacheFp) {
            std::fclose(cacheFp);
            cacheFp = nullptr;
        }
        cacheStdioBuf.clear();
        cacheStdioBuf.shrink_to_fit();
    }

    StreamInfo stream_;
    std::shared_ptr<SwitchNativeHttpClient> http_;
    std::atomic<std::uint64_t>* genPtr_ = nullptr;
    std::uint64_t myGen_ = 0;
    std::atomic<bool>* quittingPtr_ = nullptr;
    BgStreamCacheOptions cacheOpt_{};
    StreamTelemetry telemetry_{};
    bool isHttp_ = false;

    mutable std::mutex mutex_;
    std::condition_variable dataCv_;
    std::condition_variable spaceCv_;
    std::vector<std::uint8_t> ring_;
    std::int64_t winStart_ = 0;
    std::int64_t winEnd_ = 0;
    std::int64_t readPos_ = 0;
    std::int64_t totalSize_ = -1;
    bool eof_ = false;
    bool reachedContentEnd_ = false;
    bool ioError_ = false;
    bool urlExpired_ = false;
    bool closing_ = false;
    bool seekRequested_ = false;
    std::int64_t seekTarget_ = 0;
    std::atomic<std::uint64_t> activeFetchGen_{0};

    // Full-speed Spool-to-SD shared state (producer writes cacheFp, consumer reads spoolReadFp_)
    bool spoolActive_ = false;
    bool spoolComplete_ = false;
    bool spoolCommitted_ = false;
    std::string spoolPath_;
    std::int64_t spoolWritten_ = 0;
    std::int64_t spoolFlushed_ = 0;
    std::int64_t spoolFinalSize_ = 0;
    std::atomic<bool> consumerWaitingForSpool_{false};
    std::mutex spoolReadMutex_;
    std::FILE* spoolReadFp_ = nullptr;
    std::string spoolReadPath_;
    std::vector<char> spoolReadStdioBuf_;
    std::int64_t farStart_ = 0;
    std::vector<std::uint8_t> farBuf_;

#if defined(__SWITCH__)
    pthread_t thread_{};
#else
    std::thread thread_;
#endif
    bool threadStarted_ = false;
};

// --- dr_libs stream bridge callbacks ---
// Virtual baseOffset allows O(1) byte-proportional HTTP MP3 seeking without brute-force frame scans!
struct Mp3StreamBridge {
    AsyncByteStream* stream = nullptr;
    std::int64_t baseOffset = 0;
};

std::size_t mp3OnRead(void* pUserData, void* pBufferOut, std::size_t bytesToRead) {
    auto* b = static_cast<Mp3StreamBridge*>(pUserData);
    return b->stream->read(pBufferOut, bytesToRead);
}
drmp3_bool32 mp3OnSeek(void* pUserData, int offset, drmp3_seek_origin origin) {
    auto* b = static_cast<Mp3StreamBridge*>(pUserData);
    if (origin == DRMP3_SEEK_SET) {
        return b->stream->seek(b->baseOffset + static_cast<std::int64_t>(offset), SEEK_SET) ? DRMP3_TRUE : DRMP3_FALSE;
    }
    int whence = (origin == DRMP3_SEEK_CUR) ? SEEK_CUR : SEEK_END;
    return b->stream->seek(offset, whence) ? DRMP3_TRUE : DRMP3_FALSE;
}
drmp3_bool32 mp3OnTell(void* pUserData, drmp3_int64* pCursor) {
    if (!pCursor) return DRMP3_FALSE;
    auto* b = static_cast<Mp3StreamBridge*>(pUserData);
    const std::int64_t pos = b->stream->tell();
    *pCursor = (pos >= b->baseOffset) ? (pos - b->baseOffset) : 0;
    return DRMP3_TRUE;
}

std::size_t flacOnRead(void* pUserData, void* pBufferOut, std::size_t bytesToRead) {
    return static_cast<AsyncByteStream*>(pUserData)->read(pBufferOut, bytesToRead);
}
drflac_bool32 flacOnSeek(void* pUserData, int offset, drflac_seek_origin origin) {
    auto* st = static_cast<AsyncByteStream*>(pUserData);
    const std::int64_t tot = st->totalSize();
    if (origin == DRFLAC_SEEK_SET && tot > 0 && static_cast<std::int64_t>(offset) >= tot) {
        // Tell dr_flac immediately when probing beyond real EOF so binary search halves in 0ms!
        return DRFLAC_FALSE;
    }
    int whence = (origin == DRFLAC_SEEK_SET) ? SEEK_SET
        : (origin == DRFLAC_SEEK_CUR ? SEEK_CUR : SEEK_END);
    return st->seek(offset, whence) ? DRFLAC_TRUE : DRFLAC_FALSE;
}
drflac_bool32 flacOnTell(void* pUserData, drflac_int64* pCursor) {
    if (!pCursor) return DRFLAC_FALSE;
    *pCursor = static_cast<AsyncByteStream*>(pUserData)->tell();
    return DRFLAC_TRUE;
}

std::size_t wavOnRead(void* pUserData, void* pBufferOut, std::size_t bytesToRead) {
    return static_cast<AsyncByteStream*>(pUserData)->read(pBufferOut, bytesToRead);
}
drwav_bool32 wavOnSeek(void* pUserData, int offset, drwav_seek_origin origin) {
    int whence = (origin == DRWAV_SEEK_SET) ? SEEK_SET
        : (origin == DRWAV_SEEK_CUR ? SEEK_CUR : SEEK_END);
    return static_cast<AsyncByteStream*>(pUserData)->seek(offset, whence) ? DRWAV_TRUE : DRWAV_FALSE;
}
drwav_bool32 wavOnTell(void* pUserData, drwav_int64* pCursor) {
    if (!pCursor) return DRWAV_FALSE;
    *pCursor = static_cast<AsyncByteStream*>(pUserData)->tell();
    return DRWAV_TRUE;
}

enum class CodecKind {
    None,
    Mp3,
    Flac,
    Wav,
    Ogg,
};

struct ActiveDecoder {
    CodecKind kind = CodecKind::None;
    AsyncByteStream stream;
    Mp3StreamBridge mp3Bridge{&stream, 0};
    drmp3 mp3{};
    drflac* flac = nullptr;
    drwav wav{};
    stb_vorbis* vorbis = nullptr;
    std::vector<std::uint8_t> vorbisMemBuf;

    int sampleRate = 48000;
    int channels = 2;
    int knownBitrateKbps = 0;
    double fallbackDurSec = 0.0;
    std::int64_t mp3AudioStartOffset = 0;
    std::uint64_t totalSrcFrames = 0;
    std::uint64_t decodedSrcFrames = 0;

    // Linear resampler state (srcSampleRate -> 48000 Hz stereo float)
    std::vector<float> srcChunk;
    std::size_t srcChunkFrames = 0;
    double srcCursor = 0.0;
    float prevL = 0.0f;
    float prevR = 0.0f;

    void close() {
        if (kind == CodecKind::Mp3) {
            drmp3_uninit(&mp3);
        } else if (kind == CodecKind::Flac && flac) {
            drflac_close(flac);
            flac = nullptr;
        } else if (kind == CodecKind::Wav) {
            drwav_uninit(&wav);
        } else if (kind == CodecKind::Ogg && vorbis) {
            stb_vorbis_close(vorbis);
            vorbis = nullptr;
        }
        vorbisMemBuf.clear();
        vorbisMemBuf.shrink_to_fit();
        stream.close();
        mp3Bridge.baseOffset = 0;
        knownBitrateKbps = 0;
        fallbackDurSec = 0.0;
        mp3AudioStartOffset = 0;
        kind = CodecKind::None;
        srcChunkFrames = 0;
        srcCursor = 0.0;
        prevL = prevR = 0.0f;
        totalSrcFrames = 0;
        decodedSrcFrames = 0;
    }

    ~ActiveDecoder() { close(); }

    bool open(
        const StreamInfo& info,
        double fallbackDurSecArg,
        const std::shared_ptr<SwitchNativeHttpClient>& http,
        std::atomic<std::uint64_t>* genPtr,
        std::uint64_t myGen,
        std::atomic<bool>* quittingPtr,
        BgStreamCacheOptions cacheOpt,
        StreamTelemetry telemetry,
        std::string& errOut,
        bool& urlExpiredOut) {
        close();
        urlExpiredOut = false;
        if (!stream.open(info, http, genPtr, myGen, quittingPtr, std::move(cacheOpt), telemetry)) {
            urlExpiredOut = stream.hadUrlExpired();
            errOut = urlExpiredOut
                ? "音频直链已过期"
                : (stream.isHttp() ? "在线音频流连接超时或失败" : "无法打开本地音频文件");
            return false;
        }

        std::uint8_t magic[16]{};
        const std::size_t hdrLen = stream.peekHeader(magic, sizeof(magic));
        if (hdrLen < 4) {
            errOut = "音频流数据为空";
            close();
            return false;
        }

        auto hasMagic = [&](const char* tag) {
            return hdrLen >= 4 && std::memcmp(magic, tag, 4) == 0;
        };

        // Detect container / codec from magic bytes first (reliable even on extensionless CDN URLs)
        if (hasMagic("fLaC")) {
            flac = drflac_open(&flacOnRead, &flacOnSeek, &flacOnTell, &stream, nullptr);
            if (flac && flac->sampleRate > 0 && flac->channels > 0) {
                kind = CodecKind::Flac;
                sampleRate = static_cast<int>(flac->sampleRate);
                channels = static_cast<int>(flac->channels);
                totalSrcFrames = flac->totalPCMFrameCount;
                return true;
            }
            if (flac) { drflac_close(flac); flac = nullptr; }
        } else if (hasMagic("RIFF") && hdrLen >= 12 && std::memcmp(magic + 8, "WAVE", 4) == 0) {
            if (drwav_init(&wav, &wavOnRead, &wavOnSeek, &wavOnTell, &stream, nullptr) &&
                wav.sampleRate > 0 && wav.channels > 0) {
                kind = CodecKind::Wav;
                sampleRate = static_cast<int>(wav.sampleRate);
                channels = static_cast<int>(wav.channels);
                totalSrcFrames = wav.totalPCMFrameCount;
                return true;
            }
        } else if (hasMagic("OggS")) {
            int err = 0;
            if (!stream.isHttp()) {
                vorbis = stb_vorbis_open_filename(stream.url().c_str(), &err, nullptr);
            } else if (stream.totalSize() > 0 && stream.totalSize() <= 1536 * 1024) {
                vorbisMemBuf.resize(static_cast<std::size_t>(stream.totalSize()));
                const std::size_t got = stream.read(vorbisMemBuf.data(), vorbisMemBuf.size());
                vorbisMemBuf.resize(got);
                vorbis = stb_vorbis_open_memory(vorbisMemBuf.data(), static_cast<int>(vorbisMemBuf.size()), &err, nullptr);
            }
            if (vorbis) {
                stb_vorbis_info vi = stb_vorbis_get_info(vorbis);
                if (vi.sample_rate > 0 && vi.channels > 0) {
                    kind = CodecKind::Ogg;
                    sampleRate = static_cast<int>(vi.sample_rate);
                    channels = vi.channels;
                    totalSrcFrames = stb_vorbis_stream_length_in_samples(vorbis);
                    return true;
                }
                stb_vorbis_close(vorbis);
                vorbis = nullptr;
            }
        } else if (hdrLen >= 8 && std::memcmp(magic + 4, "ftyp", 4) == 0) {
            errOut = "后台轻量引擎暂不支持 M4A/AAC（请切换 MP3/FLAC 音质）";
            close();
            return false;
        }

        // Default / MP3 path (handles ID3v2 tags and raw MPEG frames)
        knownBitrateKbps = info.bitrateKbps;
        fallbackDurSec = fallbackDurSecArg;
        mp3AudioStartOffset = 0;
        if (hdrLen >= 10 && magic[0] == 'I' && magic[1] == 'D' && magic[2] == '3') {
            const std::int64_t id3Sz =
                ((static_cast<std::int64_t>(magic[6] & 0x7Fu) << 21) |
                 (static_cast<std::int64_t>(magic[7] & 0x7Fu) << 14) |
                 (static_cast<std::int64_t>(magic[8] & 0x7Fu) << 7)  |
                 static_cast<std::int64_t>(magic[9] & 0x7Fu)) + 10;
            if (id3Sz > 10 && id3Sz < 16 * 1024 * 1024) {
                mp3AudioStartOffset = id3Sz;
            }
        }
        mp3Bridge.stream = &stream;
        mp3Bridge.baseOffset = 0;
        stream.seek(0, SEEK_SET);
        std::memset(&mp3, 0, sizeof(mp3));
        if (drmp3_init(&mp3, &mp3OnRead, &mp3OnSeek, &mp3OnTell, nullptr, &mp3Bridge, nullptr) &&
            mp3.sampleRate > 0 && mp3.channels > 0) {
            kind = CodecKind::Mp3;
            sampleRate = static_cast<int>(mp3.sampleRate);
            channels = static_cast<int>(mp3.channels);
            // Infer bitrate when stream metadata omitted it (e.g. Navidrome) so Range seek never computes 0!
            if (knownBitrateKbps <= 32 && mp3.pData && mp3.dataSize >= 4) {
                for (std::size_t k = 0; k + 4 <= mp3.dataSize; ++k) {
                    if (drmp3_hdr_valid(mp3.pData + k)) {
                        const int kbps = static_cast<int>(drmp3_hdr_bitrate_kbps(mp3.pData + k));
                        if (kbps >= 32 && kbps <= 320) {
                            knownBitrateKbps = kbps;
                            break;
                        }
                    }
                }
            }
            if (!stream.isHttp()) {
                totalSrcFrames = drmp3_get_pcm_frame_count(&mp3);
            } else if (mp3.totalPCMFrameCount != DRMP3_UINT64_MAX && mp3.totalPCMFrameCount > 0) {
                totalSrcFrames = mp3.totalPCMFrameCount;
            } else if (fallbackDurSec > 0.5) {
                totalSrcFrames = static_cast<std::uint64_t>(fallbackDurSec * sampleRate);
            } else if (stream.totalSize() > 0 && knownBitrateKbps > 0) {
                const double estSec = (static_cast<double>(std::max<std::int64_t>(0, stream.totalSize() - mp3AudioStartOffset)) * 8.0) /
                    (static_cast<double>(knownBitrateKbps) * 1000.0);
                totalSrcFrames = static_cast<std::uint64_t>(estSec * sampleRate);
            }
            return true;
        }

        errOut = "不支持的音频格式或解码失败";
        close();
        return false;
    }

    double durationSec(double fallbackDur) const {
        if (totalSrcFrames > 0 && sampleRate > 0) {
            return static_cast<double>(totalSrcFrames) / static_cast<double>(sampleRate);
        }
        return fallbackDur;
    }

    double positionSec() const {
        if (sampleRate <= 0) return 0.0;
        return static_cast<double>(decodedSrcFrames) / static_cast<double>(sampleRate);
    }

    bool seekToSec(double targetSec) {
        if (kind == CodecKind::None || sampleRate <= 0) return false;
        targetSec = std::max(0.0, targetSec);
        const double totalDur = durationSec(fallbackDurSec);
        if (totalDur > 1.0 && targetSec > totalDur - 0.5) {
            targetSec = std::max(0.0, totalDur - 0.5);
        }
        const std::uint64_t targetFrame = static_cast<std::uint64_t>(targetSec * static_cast<double>(sampleRate));
        std::uint64_t actualFrame = targetFrame;
        bool ok = false;
        if (kind == CodecKind::Mp3) {
            if (!stream.isHttp() || (stream.isFullySpooled() && mp3Bridge.baseOffset == 0)) {
                ok = (drmp3_seek_to_pcm_frame(&mp3, targetFrame) == DRMP3_TRUE);
            } else {
                // O(1) instant byte-proportional Range seek for live remote HTTP MP3s (avoids dr_mp3 brute-force scan!)
                const std::int64_t totalBytes = stream.totalSize();
                std::int64_t targetByte = (targetSec <= 0.1) ? 0 : mp3AudioStartOffset;
                if (targetSec > 0.1) {
                    const std::int64_t audioBytes = (totalBytes > mp3AudioStartOffset + 4096)
                        ? (totalBytes - mp3AudioStartOffset) : 0;
                    if (audioBytes > 4096 && totalDur > 1.0) {
                        const double ratio = std::clamp(targetSec / totalDur, 0.0, 0.985);
                        targetByte = mp3AudioStartOffset + static_cast<std::int64_t>(ratio * static_cast<double>(audioBytes));
                    } else {
                        const int estKbps = (knownBitrateKbps > 32) ? knownBitrateKbps : 128;
                        targetByte = mp3AudioStartOffset +
                            static_cast<std::int64_t>(targetSec * static_cast<double>(estKbps) * 125.0);
                        if (totalBytes > 16384) targetByte = std::min(targetByte, totalBytes - 16384);
                    }
                }
                auto trySyncAt = [&](std::int64_t byteOff) -> bool {
                    drmp3_uninit(&mp3);
                    std::memset(&mp3, 0, sizeof(mp3));
                    mp3Bridge.stream = &stream;
                    mp3Bridge.baseOffset = byteOff;
                    if (stream.seek(byteOff, SEEK_SET) &&
                        drmp3_init(&mp3, &mp3OnRead, &mp3OnSeek, &mp3OnTell, nullptr, &mp3Bridge, nullptr) &&
                        mp3.sampleRate > 0 && mp3.channels > 0) {
                        sampleRate = static_cast<int>(mp3.sampleRate);
                        channels = static_cast<int>(mp3.channels);
                        return true;
                    }
                    return false;
                };
                ok = trySyncAt(targetByte);
                // If targetByte landed too close to EOF to match 10 sync frames, step back 32 KiB once
                if (!ok && !stream.hadIoError() && !stream.hadUrlExpired() &&
                    targetByte > mp3AudioStartOffset + 32768) {
                    ok = trySyncAt(targetByte - 32768);
                }
                if (!ok) {
                    // If seek failed because of a network/URL error, DO NOT silently restart from 00:00!
                    if (stream.hadIoError() || stream.hadUrlExpired() || stream.aborted()) {
                        return false;
                    }
                    // Otherwise (truly unseekable stream), recover decoder cleanly at 0
                    mp3Bridge.baseOffset = 0;
                    stream.seek(0, SEEK_SET);
                    std::memset(&mp3, 0, sizeof(mp3));
                    if (drmp3_init(&mp3, &mp3OnRead, &mp3OnSeek, &mp3OnTell, nullptr, &mp3Bridge, nullptr)) {
                        decodedSrcFrames = 0;
                        srcChunkFrames = 0;
                        srcCursor = 0.0;
                    }
                    return false;
                }
            }
        } else if (kind == CodecKind::Flac && flac) {
            if (!stream.isHttp() || stream.isFullySpooled() ||
                (flac->pSeekpoints != nullptr && flac->seekpointCount > 0)) {
                ok = (drflac_seek_to_pcm_frame(flac, targetFrame) == DRFLAC_TRUE);
                if (ok) actualFrame = flac->currentPCMFrame;
            } else if (stream.totalSize() > static_cast<std::int64_t>(flac->firstFLACFramePosInBytes) + 4096 &&
                       totalSrcFrames > 0) {
                // Fast O(1..2) bounded HTTP FLAC seek using real Content-Length (eliminates 10-step TLS binary search!)
                const drflac_uint64 lo = flac->firstFLACFramePosInBytes;
                const drflac_uint64 hi = static_cast<drflac_uint64>(stream.totalSize() - 1);
                const double ratio = std::clamp(
                    static_cast<double>(targetFrame) / static_cast<double>(totalSrcFrames), 0.0, 0.988);
                const drflac_uint64 estByte = lo + static_cast<drflac_uint64>(ratio * static_cast<double>(hi - lo));
                drflac_uint64 landed = lo;
                if (drflac__seek_to_approximate_flac_frame_to_byte(flac, estByte, lo, hi, &landed) == DRFLAC_TRUE) {
                    // Optional single refinement step if landed > 5 seconds away from target
                    const std::int64_t diffFrames = static_cast<std::int64_t>(targetFrame) -
                                                    static_cast<std::int64_t>(flac->currentPCMFrame);
                    if (std::llabs(diffFrames) > static_cast<std::int64_t>(sampleRate) * 5 &&
                        flac->currentPCMFrame > 0 && landed > lo) {
                        const double bytesPerFrame = static_cast<double>(landed - lo) /
                                                     static_cast<double>(flac->currentPCMFrame);
                        const double refined = static_cast<double>(lo) + bytesPerFrame * static_cast<double>(targetFrame);
                        const drflac_uint64 refByte = std::clamp<drflac_uint64>(
                            static_cast<drflac_uint64>(std::max(0.0, refined)), lo, hi);
                        drflac_uint64 landed2 = landed;
                        if (drflac__seek_to_approximate_flac_frame_to_byte(flac, refByte, lo, hi, &landed2) == DRFLAC_TRUE) {
                            landed = landed2;
                        }
                    }
                    actualFrame = flac->currentPCMFrame;
                    ok = true;
                }
            } else {
                ok = (drflac_seek_to_pcm_frame(flac, targetFrame) == DRFLAC_TRUE);
                if (ok) actualFrame = flac->currentPCMFrame;
            }
        } else if (kind == CodecKind::Wav) {
            ok = (drwav_seek_to_pcm_frame(&wav, targetFrame) == DRWAV_TRUE);
        } else if (kind == CodecKind::Ogg && vorbis) {
            ok = (stb_vorbis_seek(vorbis, static_cast<unsigned int>(targetFrame)) != 0);
        }
        if (ok) {
            decodedSrcFrames = actualFrame;
            srcChunkFrames = 0;
            srcCursor = 0.0;
        }
        return ok;
    }

    std::size_t readStereo48k(float* outStereo, std::size_t outFrames) {
        if (kind == CodecKind::None || !outStereo || outFrames == 0) return 0;

        if (sampleRate == BgAudioEngine::kOutSampleRate) {
            return decodeRawStereo(outStereo, outFrames);
        }

        const double step = static_cast<double>(sampleRate) / static_cast<double>(BgAudioEngine::kOutSampleRate);
        std::size_t produced = 0;
        while (produced < outFrames) {
            if (srcChunkFrames == 0 || srcCursor >= static_cast<double>(srcChunkFrames)) {
                if (srcChunkFrames > 0) {
                    prevL = srcChunk[(srcChunkFrames - 1) * 2 + 0];
                    prevR = srcChunk[(srcChunkFrames - 1) * 2 + 1];
                    srcCursor -= static_cast<double>(srcChunkFrames);
                }
                constexpr std::size_t kRefillFrames = 2048;
                if (srcChunk.size() != kRefillFrames * 2) {
                    srcChunk.resize(kRefillFrames * 2);
                }
                srcChunkFrames = decodeRawStereo(srcChunk.data(), kRefillFrames);
                if (srcChunkFrames == 0) break;
            }

            const std::size_t idx = static_cast<std::size_t>(srcCursor);
            const float frac = static_cast<float>(srcCursor - static_cast<double>(idx));
            const float l0 = (idx == 0) ? prevL : srcChunk[(idx - 1) * 2 + 0];
            const float r0 = (idx == 0) ? prevR : srcChunk[(idx - 1) * 2 + 1];
            const float l1 = srcChunk[idx * 2 + 0];
            const float r1 = srcChunk[idx * 2 + 1];

            outStereo[produced * 2 + 0] = l0 + (l1 - l0) * frac;
            outStereo[produced * 2 + 1] = r0 + (r1 - r0) * frac;
            ++produced;
            srcCursor += step;
        }
        return produced;
    }

private:
    std::size_t decodeRawStereo(float* outStereo, std::size_t frames) {
        if (stream.aborted()) return 0;

        std::size_t got = 0;
        if (channels == 2) {
            if (kind == CodecKind::Mp3) {
                got = static_cast<std::size_t>(drmp3_read_pcm_frames_f32(&mp3, frames, outStereo));
            } else if (kind == CodecKind::Flac && flac) {
                got = static_cast<std::size_t>(drflac_read_pcm_frames_f32(flac, frames, outStereo));
            } else if (kind == CodecKind::Wav) {
                got = static_cast<std::size_t>(drwav_read_pcm_frames_f32(&wav, frames, outStereo));
            } else if (kind == CodecKind::Ogg && vorbis) {
                got = static_cast<std::size_t>(stb_vorbis_get_samples_float_interleaved(
                    vorbis, 2, outStereo, static_cast<int>(frames * 2)));
            }
        } else {
            const int ch = std::max(1, channels);
            std::vector<float> tmp(frames * static_cast<std::size_t>(ch));
            if (kind == CodecKind::Mp3) {
                got = static_cast<std::size_t>(drmp3_read_pcm_frames_f32(&mp3, frames, tmp.data()));
            } else if (kind == CodecKind::Flac && flac) {
                got = static_cast<std::size_t>(drflac_read_pcm_frames_f32(flac, frames, tmp.data()));
            } else if (kind == CodecKind::Wav) {
                got = static_cast<std::size_t>(drwav_read_pcm_frames_f32(&wav, frames, tmp.data()));
            } else if (kind == CodecKind::Ogg && vorbis) {
                got = static_cast<std::size_t>(stb_vorbis_get_samples_float_interleaved(
                    vorbis, ch, tmp.data(), static_cast<int>(frames * static_cast<std::size_t>(ch))));
            }
            for (std::size_t i = 0; i < got; ++i) {
                const float l = tmp[i * static_cast<std::size_t>(ch) + 0];
                const float r = (ch >= 2) ? tmp[i * static_cast<std::size_t>(ch) + 1] : l;
                outStereo[i * 2 + 0] = l;
                outStereo[i * 2 + 1] = r;
            }
        }
        decodedSrcFrames += got;
        return got;
    }
};

} // namespace

BgAudioEngine::BgAudioEngine(std::shared_ptr<SwitchNativeHttpClient> http)
    : http_(std::move(http)) {}

BgAudioEngine::~BgAudioEngine() {
    shutdown();
}

#if defined(__SWITCH__)
void* BgAudioEngine::playbackThreadEntry(void* arg) {
    // Real-time audio decode & audout feeding gets priority 32 on Core 3 (NPDM allows [24..63]),
    // keeping audio completely immune to HTTP/TLS prefetch (50), cover/API worker (52), and IPC (48)!
    svcSetThreadPriority(CUR_THREAD_HANDLE, 32);
    try {
        static_cast<BgAudioEngine*>(arg)->playbackThreadMain();
    } catch (const std::exception& e) {
        logAudioDiag("playback_top", e.what());
    } catch (...) {
        logAudioDiag("playback_top", "unknown exception");
    }
    return nullptr;
}
#endif

bool BgAudioEngine::init() {
    if (initialized_.exchange(true)) return true;
    quitting_.store(false, std::memory_order_release);
#if defined(__SWITCH__)
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 96 * 1024);
    playStarted_ = (pthread_create(&playThread_, &attr, &BgAudioEngine::playbackThreadEntry, this) == 0);
    pthread_attr_destroy(&attr);
    return playStarted_;
#else
    playThread_ = std::thread(&BgAudioEngine::playbackThreadMain, this);
    return true;
#endif
}

void BgAudioEngine::shutdown() {
    if (!initialized_.exchange(false)) return;
    quitting_.store(true, std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_acq_rel);
    cmdCv_.notify_all();
#if defined(__SWITCH__)
    if (playStarted_) {
        pthread_join(playThread_, nullptr);
        playStarted_ = false;
    }
#else
    if (playThread_.joinable()) playThread_.join();
#endif
}

void BgAudioEngine::playStream(
    const StreamInfo& stream,
    double knownDurationSec,
    double startPosSec,
    BgStreamCacheOptions cacheOpt) {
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
    positionSec_.store(clampedStart, std::memory_order_release);
    if (knownDurationSec > 0.0) {
        durationSec_.store(knownDurationSec, std::memory_order_release);
    }
    bufferPercent_.store(0, std::memory_order_release);
    retryCount_.store(0, std::memory_order_release);
    netSpeedKBps_.store(0, std::memory_order_release);
    healthyPlayMs_.store(0, std::memory_order_release);
    state_.store(BgPlayState::Loading, std::memory_order_release);
    cmdCv_.notify_all();
}

void BgAudioEngine::stop() {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        hasPendingStop_ = true;
        hasPendingOpen_ = false;
        hasPendingSeek_ = false;
    }
    paused_.store(false, std::memory_order_release);
    positionSec_.store(0.0, std::memory_order_release);
    netState_.store(BgNetState::Idle, std::memory_order_release);
    bufferPercent_.store(0, std::memory_order_release);
    retryCount_.store(0, std::memory_order_release);
    netSpeedKBps_.store(0, std::memory_order_release);
    healthyPlayMs_.store(0, std::memory_order_release);
    state_.store(BgPlayState::Idle, std::memory_order_release);
    cmdCv_.notify_all();
}

void BgAudioEngine::markError(const std::string& errMsg) {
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
    paused_.store(false, std::memory_order_release);
    netState_.store(BgNetState::NetError, std::memory_order_release);
    netSpeedKBps_.store(0, std::memory_order_release);
    state_.store(BgPlayState::Error, std::memory_order_release);
    cmdCv_.notify_all();
}

void BgAudioEngine::setPaused(bool paused) {
    paused_.store(paused, std::memory_order_release);
    const BgPlayState s = state();
    if (s == BgPlayState::Playing && paused) state_.store(BgPlayState::Paused, std::memory_order_release);
    else if (s == BgPlayState::Paused && !paused) state_.store(BgPlayState::Playing, std::memory_order_release);
    cmdCv_.notify_all();
}

void BgAudioEngine::togglePause() {
    setPaused(!paused_.load(std::memory_order_acquire));
}

void BgAudioEngine::seekTo(double targetSec) {
    const double dur = durationSec_.load(std::memory_order_acquire);
    const double clamped = std::max(0.0, dur > 0.5 ? std::min(targetSec, dur - 0.2) : targetSec);
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        hasPendingSeek_ = true;
        pendingSeekSec_ = clamped;
    }
    positionSec_.store(clamped, std::memory_order_release);
    cmdCv_.notify_all();
}

void BgAudioEngine::setMusicVolume(float vol) {
    musicVolume_.store(std::clamp(vol, 0.0f, 1.0f), std::memory_order_release);
}

void BgAudioEngine::setGameVolume(float vol) {
    gameVolume_.store(std::clamp(vol, 0.0f, 1.0f), std::memory_order_release);
    gameVolDirty_.store(true, std::memory_order_release);
}

std::string BgAudioEngine::lastError() const {
    std::lock_guard<std::mutex> lock(errMutex_);
    return lastError_;
}

AudioBands BgAudioEngine::latestBands() const {
    std::lock_guard<std::mutex> lock(bandsMutex_);
    return bands_;
}

void BgAudioEngine::setOnTrackEnded(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(cbMutex_);
    onTrackEnded_ = std::move(cb);
}

void BgAudioEngine::setOnStreamNeedRecover(std::function<void(double resumePosSec, bool urlExpired)> cb) {
    std::lock_guard<std::mutex> lock(cbMutex_);
    onStreamNeedRecover_ = std::move(cb);
}

void BgAudioEngine::pollGameVolume(bool force) {
#if defined(__SWITCH__)
    const bool dirty = gameVolDirty_.exchange(false, std::memory_order_acq_rel);
    if (!dirty && !force) return;

    u64 appPid = 0;
    if (R_SUCCEEDED(pmdmntInitialize())) {
        Result prc = pmdmntGetApplicationProcessId(&appPid);
        pmdmntExit();
        if (R_FAILED(prc)) appPid = 0;
    }
    if (appPid == 0) {
        lastGamePid_ = 0;
        return;
    }
    if (!dirty && appPid == lastGamePid_) {
        return;
    }

    const float targetVol = gameVolume_.load(std::memory_order_acquire);
    bool applied = false;

    // Short-lived aud:a session avoids permanently locking the single-client aud:a service
    if (hosversionAtLeast(11, 0, 0)) {
        if (R_SUCCEEDED(audaInitialize())) {
            applied = R_SUCCEEDED(audaSetAudioOutputProcessMasterVolume(appPid, 0, targetVol));
            audaExit();
        }
    } else {
        if (R_SUCCEEDED(audoutaInitialize())) {
            applied = R_SUCCEEDED(audoutaSetProcessMasterVolume(appPid, 0, targetVol));
            audoutaExit();
        }
    }

    gameAudioAvailable_.store(applied, std::memory_order_release);
    if (applied) {
        lastGamePid_ = appPid;
    }
#else
    (void)force;
#endif
}

void BgAudioEngine::playbackThreadMain() {
#if defined(__SWITCH__)
    bool audReady = false;
    void* pcmPool[kAudOutBufCount] = {};
    AudioOutBuffer outBufs[kAudOutBufCount]{};
    bool inFlight[kAudOutBufCount] = {};
    int nextSlot = 0;

    auto ensureAudOut = [&]() -> bool {
        if (audReady) return true;
        if (R_FAILED(audoutInitialize())) return false;
        if (R_FAILED(audoutStartAudioOut())) {
            audoutExit();
            return false;
        }
        for (int i = 0; i < kAudOutBufCount; ++i) {
            pcmPool[i] = memalign(0x1000, kAudOutBytes);
            if (!pcmPool[i]) return false;
            std::memset(pcmPool[i], 0, kAudOutBytes);
            outBufs[i].next = nullptr;
            outBufs[i].buffer = pcmPool[i];
            outBufs[i].buffer_size = kAudOutBytes;
            outBufs[i].data_size = kAudOutBytes;
            outBufs[i].data_offset = 0;
            inFlight[i] = false;
        }
        nextSlot = 0;
        audReady = true;
        return true;
    };

    auto markReleased = [&](AudioOutBuffer* released, u32 count) {
        if (count == 0) return;
        bool matched = false;
        if (released) {
            for (int i = 0; i < kAudOutBufCount; ++i) {
                if (&outBufs[i] == released) {
                    inFlight[i] = false;
                    matched = true;
                    break;
                }
            }
        }
        if (!matched || count > 1) {
            for (int i = 0; i < kAudOutBufCount; ++i) {
                if (!inFlight[i]) continue;
                bool stillQueued = false;
                if (R_SUCCEEDED(audoutContainsAudioOutBuffer(&outBufs[i], &stillQueued)) && !stillQueued) {
                    inFlight[i] = false;
                }
            }
        }
    };

    auto flushAudOut = [&]() {
        if (!audReady) return;
        if (hosversionAtLeast(4, 0, 0)) {
            bool flushed = false;
            audoutFlushAudioOutBuffers(&flushed);
        }
        for (int tries = 0; tries < kAudOutBufCount + 2; ++tries) {
            bool anyBusy = false;
            for (int i = 0; i < kAudOutBufCount; ++i) {
                if (inFlight[i]) { anyBusy = true; break; }
            }
            if (!anyBusy) break;
            AudioOutBuffer* released = nullptr;
            u32 count = 0;
            if (R_FAILED(audoutWaitPlayFinish(&released, &count, 150000000ULL)) || count == 0) {
                break;
            }
            markReleased(released, count);
        }
        for (int i = 0; i < kAudOutBufCount; ++i) {
            bool stillQueued = false;
            if (inFlight[i] && R_SUCCEEDED(audoutContainsAudioOutBuffer(&outBufs[i], &stillQueued)) && !stillQueued) {
                inFlight[i] = false;
            }
        }
    };
#endif

    // Heap-allocate ActiveDecoder to keep audio thread stack ultra-lean
    auto decoder = std::make_unique<ActiveDecoder>();
    std::vector<float> mixFloat(kAudOutFrames * 2, 0.0f);
    float smoothGain = musicVolume_.load(std::memory_order_acquire);
    float lpSub = 0.0f;
    float lpBass = 0.0f;
    float lpMid = 0.0f;
    float lpHi = 0.0f;
    BeatFluxTracker beatTracker;
    double clockFloorSec = 0.0;

    while (!quitting_.load(std::memory_order_acquire)) {
        bool doOpen = false, doStop = false, doSeek = false;
        StreamInfo openInfo;
        double openDur = 0.0;
        double openStartPos = 0.0;
        BgStreamCacheOptions openCacheOpt{};
        double seekTarget = 0.0;

        {
            std::unique_lock<std::mutex> lock(cmdMutex_);
            if (!hasPendingOpen_ && !hasPendingStop_ && !hasPendingSeek_ &&
                (decoder->kind == CodecKind::None || paused_.load(std::memory_order_acquire))) {
                cmdCv_.wait_for(lock, std::chrono::milliseconds(100));
            }
            if (quitting_.load(std::memory_order_acquire)) break;
            if (hasPendingStop_) {
                doStop = true;
                hasPendingStop_ = false;
            }
            if (hasPendingOpen_) {
                doOpen = true;
                openInfo = pendingStream_;
                openDur = pendingDuration_;
                openStartPos = pendingStartPos_;
                openCacheOpt = pendingCacheOpt_;
                hasPendingOpen_ = false;
            }
            if (hasPendingSeek_) {
                doSeek = true;
                seekTarget = pendingSeekSec_;
                hasPendingSeek_ = false;
            }
        }

        if (doStop) {
            decoder->close();
            beatTracker.reset();
#if defined(__SWITCH__)
            flushAudOut();
#endif
            {
                std::lock_guard<std::mutex> bl(bandsMutex_);
                bands_ = AudioBands{};
            }
            if (state_.load(std::memory_order_acquire) != BgPlayState::Error) {
                state_.store(BgPlayState::Idle, std::memory_order_release);
            }
            continue;
        }

        if (doOpen) {
#if defined(__SWITCH__)
            flushAudOut();
#endif
            const std::uint64_t myGen = generation_.load(std::memory_order_acquire);
            StreamTelemetry tel{&netState_, &bufferPercent_, &retryCount_, &netSpeedKBps_};
            std::string err;
            bool urlExpired = false;
            bool opened = false;
            try {
                opened = decoder->open(openInfo, openDur, http_, &generation_, myGen, &quitting_, openCacheOpt, tel, err, urlExpired);
            } catch (const std::exception& e) {
                logAudioDiag("open", e.what());
                decoder->close();
                err = "解码器初始化异常";
                opened = false;
            } catch (...) {
                logAudioDiag("open", "unknown exception");
                decoder->close();
                err = "解码器内存不足或异常";
                opened = false;
            }
            if (opened) {
                const double dur = decoder->durationSec(openDur);
                durationSec_.store(dur, std::memory_order_release);
                clockFloorSec = 0.0;
                bool resumeSeekNetFailed = false;
                if (openStartPos > 0.25) {
                    const double startTarget = (dur > 1.0) ? std::min(openStartPos, dur - 0.5) : openStartPos;
                    if (decoder->seekToSec(startTarget)) {
                        clockFloorSec = decoder->positionSec();
                    } else if (decoder->stream.hadIoError() || decoder->stream.hadUrlExpired()) {
                        urlExpired = decoder->stream.hadUrlExpired();
                        err = urlExpired ? "音频直链已过期" : "断点定位重连失败";
                        resumeSeekNetFailed = true;
                    }
                }
                if (resumeSeekNetFailed) {
                    decoder->close();
                    opened = false;
                } else {
                    healthyPlayMs_.store(0, std::memory_order_release);
                    positionSec_.store(clockFloorSec, std::memory_order_release);
                    state_.store(paused_.load(std::memory_order_acquire) ? BgPlayState::Paused : BgPlayState::Playing,
                                 std::memory_order_release);
                }
            }
            if (!opened) {
                if (generation_.load(std::memory_order_acquire) == myGen && !quitting_.load(std::memory_order_acquire)) {
                    {
                        std::lock_guard<std::mutex> el(errMutex_);
                        lastError_ = err;
                    }
                    // Preserve openStartPos so manual A-retry resumes at exact position instead of 00:00!
                    if (openStartPos > 0.25) {
                        positionSec_.store(openStartPos, std::memory_order_release);
                    }
                    netState_.store(BgNetState::NetError, std::memory_order_release);
                    netSpeedKBps_.store(0, std::memory_order_release);
                    state_.store(BgPlayState::Error, std::memory_order_release);
                    const bool isHttpUrl = (openInfo.url.rfind("http://", 0) == 0 || openInfo.url.rfind("https://", 0) == 0);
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

        if (doSeek && decoder->kind != CodecKind::None) {
#if defined(__SWITCH__)
            flushAudOut();
#endif
            if (decoder->seekToSec(seekTarget)) {
                clockFloorSec = decoder->positionSec();
                positionSec_.store(clockFloorSec, std::memory_order_release);
            }
        }

        if (decoder->kind == CodecKind::None || paused_.load(std::memory_order_acquire)) {
            {
                std::lock_guard<std::mutex> bl(bandsMutex_);
                bands_.bass *= 0.85f;
                bands_.mid *= 0.85f;
                bands_.treble *= 0.85f;
                bands_.peakPower *= 0.85f;
                bands_.kickEnergy *= 0.78f;
                bands_.snareEnergy *= 0.78f;
                bands_.hihatEnergy *= 0.72f;
                bands_.beatImpact *= 0.80f;
                bands_.downbeatImpact *= 0.82f;
            }
            continue;
        }

        // Decode next 4096 stereo 48kHz frames (~85.3 ms) directly from 256 KiB RAM ring buffer
        std::size_t got = 0;
        try {
            got = decoder->readStereo48k(mixFloat.data(), kAudOutFrames);
        } catch (const std::exception& e) {
            logAudioDiag("decode", e.what());
            decoder->close();
            state_.store(BgPlayState::Error, std::memory_order_release);
            continue;
        } catch (...) {
            logAudioDiag("decode", "unknown exception");
            decoder->close();
            state_.store(BgPlayState::Error, std::memory_order_release);
            continue;
        }
        if (got == 0) {
            const bool interrupted = decoder->stream.aborted();
            const bool hadIoErr = decoder->stream.hadIoError();
            const bool urlExp = decoder->stream.hadUrlExpired();
            const bool trueEof = decoder->stream.reachedContentEnd();
            const bool wasHttp = decoder->stream.isHttp();
            const double curPos = positionSec_.load(std::memory_order_acquire);
            const double totalDur = durationSec_.load(std::memory_order_acquire);
            // NEVER treat a clean Content-Length EOF (e.g. 30s/60s trial or VBR duration drift) as a network crash!
            const bool prematureHttpEnd = wasHttp && !trueEof && totalDur > 12.0 && curPos > 1.0 && (curPos < totalDur - 4.0);
            decoder->close();
            if (!interrupted && !quitting_.load(std::memory_order_acquire)) {
                if (hadIoErr || urlExp || prematureHttpEnd) {
                    char dbg[160];
                    std::snprintf(dbg, sizeof(dbg), "pos=%.1f/%.1f io=%d exp=%d eof=%d",
                                  curPos, totalDur, hadIoErr ? 1 : 0, urlExp ? 1 : 0, trueEof ? 1 : 0);
                    logAudioDiag("recover", dbg);
                    {
                        std::lock_guard<std::mutex> el(errMutex_);
                        lastError_ = urlExp ? "音频直链已过期，正在刷新" : "网络连接中断，尝试断点续播";
                    }
                    netState_.store(BgNetState::NetError, std::memory_order_release);
                    netSpeedKBps_.store(0, std::memory_order_release);
                    state_.store(BgPlayState::Error, std::memory_order_release);
                    std::function<void(double, bool)> rcb;
                    {
                        std::lock_guard<std::mutex> cl(cbMutex_);
                        rcb = onStreamNeedRecover_;
                    }
                    if (rcb) rcb(curPos, urlExp);
                } else {
                    state_.store(BgPlayState::Idle, std::memory_order_release);
                    std::function<void()> cb;
                    {
                        std::lock_guard<std::mutex> cl(cbMutex_);
                        cb = onTrackEnded_;
                    }
                    if (cb) cb();
                }
            }
            continue;
        }

        if (got >= kAudOutFrames / 2) {
            const std::uint32_t prevMs = healthyPlayMs_.load(std::memory_order_relaxed);
            if (prevMs < 600000u) {
                healthyPlayMs_.store(prevMs + 85u, std::memory_order_release);
            }
        }

        if (got < kAudOutFrames) {
            std::memset(mixFloat.data() + got * 2, 0, (kAudOutFrames - got) * 2 * sizeof(float));
        }

        const float targetGain = musicVolume_.load(std::memory_order_acquire);
        float sumRms = 0.0f, sumBass = 0.0f, sumMid = 0.0f, sumHigh = 0.0f;

#if defined(__SWITCH__)
        if (!ensureAudOut()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        // Wait only if the next ring slot is still queued in hardware (keeping 3 buffers = 256 ms ahead!)
        while (inFlight[nextSlot] && !quitting_.load(std::memory_order_acquire)) {
            AudioOutBuffer* released = nullptr;
            u32 count = 0;
            Result rc = audoutWaitPlayFinish(&released, &count, 250000000ULL);
            if (R_SUCCEEDED(rc) && count > 0) {
                markReleased(released, count);
            }
            if (generation_.load(std::memory_order_acquire) != 0) {
                std::lock_guard<std::mutex> lk(cmdMutex_);
                if (hasPendingOpen_ || hasPendingStop_ || hasPendingSeek_) break;
            }
        }
        if (inFlight[nextSlot]) continue;
        auto* dst = static_cast<std::int16_t*>(pcmPool[nextSlot]);
#else
        std::vector<std::int16_t> dummyDst(kAudOutFrames * 2);
        std::int16_t* dst = dummyDst.data();
#endif

        constexpr std::size_t kBeatSubFrames = 1024; // 21.3ms sub-blocks for crisp drum onset timing
        float subSumKick = 0.0f, subSumSnare = 0.0f, subSumHihat = 0.0f;
        float peakKick = 0.0f, peakSnare = 0.0f, peakHihat = 0.0f;
        float peakBeat = 0.0f, peakDownbeat = 0.0f;
        std::uint32_t latestBeatCnt = 0;

        for (std::size_t i = 0; i < kAudOutFrames; ++i) {
            smoothGain += (targetGain - smoothGain) * 0.0025f;
            const float l = mixFloat[i * 2 + 0];
            const float r = mixFloat[i * 2 + 1];
            const float mono = 0.5f * (l + r);

            lpSub  += (mono - lpSub)  * 0.013f; // ~100 Hz sub-bass kick body
            lpBass += (mono - lpBass) * 0.032f; // ~245 Hz bass
            lpMid  += (mono - lpMid)  * 0.24f;  // ~1.8 kHz mid/snare upper
            lpHi   += (mono - lpHi)   * 0.52f;  // ~5.0 kHz hi-hat split
            const float midBand = lpMid - lpBass;
            const float highBand = mono - lpMid;
            const float hihatBand = mono - lpHi;
            sumBass += lpBass * lpBass;
            sumMid  += midBand * midBand;
            sumHigh += highBand * highBand;
            sumRms  += mono * mono;
            subSumKick  += lpSub * lpSub;
            subSumSnare += midBand * midBand;
            subSumHihat += hihatBand * hihatBand;

            if (((i + 1) & (kBeatSubFrames - 1)) == 0) {
                const float invSub = 1.0f / static_cast<float>(kBeatSubFrames);
                const float kRms = std::clamp(std::sqrt(subSumKick  * invSub) * 4.4f, 0.0f, 1.0f);
                const float sRms = std::clamp(std::sqrt(subSumSnare * invSub) * 4.6f, 0.0f, 1.0f);
                const float hRms = std::clamp(std::sqrt(subSumHihat * invSub) * 6.2f, 0.0f, 1.0f);
                const auto br = beatTracker.update(
                    kRms, sRms, hRms, static_cast<float>(kBeatSubFrames) / static_cast<float>(kOutSampleRate));
                peakKick = std::max(peakKick, br.kick);
                peakSnare = std::max(peakSnare, br.snare);
                peakHihat = std::max(peakHihat, br.hihat);
                peakBeat = std::max(peakBeat, br.beatImpact);
                peakDownbeat = std::max(peakDownbeat, br.downbeatImpact);
                latestBeatCnt = br.beatCount;
                subSumKick = subSumSnare = subSumHihat = 0.0f;
            }

            const float sl = std::clamp(l * smoothGain, -1.0f, 1.0f);
            const float sr = std::clamp(r * smoothGain, -1.0f, 1.0f);
            dst[i * 2 + 0] = static_cast<std::int16_t>(sl * 32767.0f);
            dst[i * 2 + 1] = static_cast<std::int16_t>(sr * 32767.0f);
        }

        const float invN = 1.0f / static_cast<float>(kAudOutFrames);
        {
            std::lock_guard<std::mutex> bl(bandsMutex_);
            bands_.bass      = bands_.bass      * 0.65f + std::clamp(std::sqrt(sumBass * invN) * 3.8f, 0.0f, 1.0f) * 0.35f;
            bands_.mid       = bands_.mid       * 0.65f + std::clamp(std::sqrt(sumMid  * invN) * 4.2f, 0.0f, 1.0f) * 0.35f;
            bands_.treble    = bands_.treble    * 0.65f + std::clamp(std::sqrt(sumHigh * invN) * 4.8f, 0.0f, 1.0f) * 0.35f;
            bands_.peakPower = bands_.peakPower * 0.65f + std::clamp(std::sqrt(sumRms  * invN) * 3.2f, 0.0f, 1.0f) * 0.35f;
            bands_.kickEnergy = peakKick;
            bands_.snareEnergy = peakSnare;
            bands_.hihatEnergy = peakHihat;
            bands_.beatImpact = peakBeat;
            bands_.downbeatImpact = peakDownbeat;
            bands_.beatCount = latestBeatCnt;
        }

#if defined(__SWITCH__)
        outBufs[nextSlot].data_size = kAudOutBytes;
        if (R_SUCCEEDED(audoutAppendAudioOutBuffer(&outBufs[nextSlot]))) {
            inFlight[nextSlot] = true;
            nextSlot = (nextSlot + 1) % kAudOutBufCount;
        }
        // Compensate for queued hardware audout buffers so reported clock matches actual heard audio!
        int activeQueued = 0;
        for (int i = 0; i < kAudOutBufCount; ++i) {
            if (inFlight[i]) ++activeQueued;
        }
        const double hwLatencySec = static_cast<double>(activeQueued) *
            (static_cast<double>(kAudOutFrames) / static_cast<double>(kOutSampleRate));
        const double heardPos = std::max(clockFloorSec, decoder->positionSec() - hwLatencySec);
        positionSec_.store(heardPos, std::memory_order_release);
#else
        positionSec_.store(decoder->positionSec(), std::memory_order_release);
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
#endif
    }

    decoder->close();
#if defined(__SWITCH__)
    if (audReady) {
        flushAudOut();
        audoutStopAudioOut();
        audoutExit();
        for (int i = 0; i < kAudOutBufCount; ++i) {
            if (pcmPool[i]) {
                std::free(pcmPool[i]);
                pcmPool[i] = nullptr;
            }
        }
    }
#endif
}

} // namespace folia::sys
