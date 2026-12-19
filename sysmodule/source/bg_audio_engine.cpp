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

// Additional lightweight decoders (zero FFmpeg): AAC (FAAD2), ALAC (Apple open source),
// Ogg Opus (libopus), MP4/M4A demux (minimp4), AIFF (built-in PCM parser).
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wcast-function-type"
#include "faad2/include/neaacdec.h"
#include "alac/ALACDecoder.h"
#include "alac/ALACBitUtilities.h"
#include "opus/include/opus.h"
#include "opus/include/opus_multistream.h"
#define MINIMP4_IMPLEMENTATION
#define MP4D_INFO_SUPPORTED 1
#define MP4D_TIMESTAMPS_SUPPORTED 1
#define MP4D_AVC_SUPPORTED 0
#define MP4D_HEVC_SUPPORTED 0
#define MP4D_AV1_SUPPORTED 0
#define MP4D_PRINT_INFO_SUPPORTED 0
#include "minimp4/minimp4.h"
#pragma GCC diagnostic pop

#include "folia/audio_probe.hpp"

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
            spoolFinalSize_ = 0;
            farStart_ = 0;
            farBuf_.clear();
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
            const std::int64_t availStart = spoolActive_ ? std::max(winEnd_, spoolWritten_) : winEnd_;
            if (availStart >= static_cast<std::int64_t>(kRingInitialWarmup) || (eof_ && availStart > 0)) {
                return true;
            }
            if (ioError_ || (eof_ && availStart == 0)) {
                lock.unlock();
                close();
                return false;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                const bool haveEnough = (availStart >= 4096);
                if (!haveEnough) {
                    ioError_ = true;
                    setNetState(BgNetState::NetError);
                    lock.unlock();
                    close();
                }
                return haveEnough;
            }
            dataCv_.wait_for(lock, std::chrono::milliseconds(30));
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

        // Always close the single shared handle before commit/abort rename/remove on Horizon OS
        spoolFile_.close();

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

            // 2. Single-handle shared spool / committed .dat path: reads immediately from the same
            //    open O_RDWR handle (or RAM staging/read-ahead buffer) without EVER hitting Horizon TargetLocked!
            if (spoolActive_ && readPos_ >= 0 && readPos_ < spoolWritten_) {
                if (!farBuf_.empty()) {
                    farBuf_.clear();
                    farBuf_.shrink_to_fit();
                }
                const std::int64_t pos = readPos_;
                const std::size_t avail = static_cast<std::size_t>(spoolWritten_ - pos);
                const std::size_t want = std::min(bytes - totalRead, avail);
                lock.unlock();

                const std::size_t got = spoolFile_.readAt(pos, out + totalRead, want);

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
                dataCv_.wait_for(lock, std::chrono::milliseconds(15));
                continue;
            }

            // 3. Spool download in flight: wait briefly if nearby (<= 128 KiB), or serve far-ahead seek via
            //    a separate 64 KiB Range window WITHOUT interrupting the background 0->EOF full-song download!
            if (spoolActive_ && !spoolComplete_) {
                if (readPos_ < spoolWritten_ + 128 * 1024) {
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
        const std::int64_t availEnd = spoolActive_ ? std::max(winEnd_, spoolWritten_) : winEnd_;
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

        // Full-speed single-handle spool-to-SD writer (SharedSpoolFile):
        // Uses ONE O_RDWR handle so the audio thread reads immediately while the producer downloads
        // 100% of the song at full Wi-Fi speed without hitting Horizon OS ResultFsTargetLocked (0x202)!
        bool cacheOpen = false;
        std::string cachePartPath;
        std::int64_t cacheWritten = 0;
        bool cacheDisabled = !(cacheOpt_.cache && !cacheOpt_.cacheKey.empty() && cacheOpt_.cache->limitMb() > 0);
        bool spoolFinalized = false;

        // IMPORTANT: Must be called WITHOUT holding `mutex_` to avoid lock inversion with `spoolFile_`.
        auto abortCacheRecording = [&]() {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                spoolActive_ = false;
                spoolComplete_ = false;
                spoolWritten_ = 0;
                spoolFinalSize_ = 0;
            }
            spoolFile_.close();
            cacheOpen = false;
            cachePartPath.clear();
            cacheWritten = 0;
            cacheDisabled = true;
        };

        // IMPORTANT: Must be called WITHOUT holding `mutex_`.
        auto ensureCacheOpenAtZero = [&](std::int64_t knownTotal) {
            if (cacheDisabled || cacheOpen || spoolFinalized || curOffset != 0) return;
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
            // 64 KiB write coalescing + 32 KiB read-ahead fits comfortably inside folia-sys's 3.0 MiB heap!
            if (!spoolFile_.openForWriteRead(cachePartPath, 64 * 1024, 32 * 1024)) {
                cacheDisabled = true;
                cachePartPath.clear();
                return;
            }
            cacheOpen = true;
            cacheWritten = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                spoolPath_ = cachePartPath;
                spoolActive_ = true;
                spoolComplete_ = false;
                spoolCommitted_ = false;
                spoolWritten_ = 0;
                spoolFinalSize_ = 0;
            }
        };

        // Atomically flushes, promotes .part -> .dat mid-song, and reopens .dat read-only under SharedSpoolFile::ioMutex_.
        // IMPORTANT: Must be called WITHOUT holding `mutex_`.
        auto finishAndCommitSpool = [&](std::int64_t expectedTotal) {
            if (!cacheOpen || spoolFinalized) return;
            spoolFinalized = true;
            cacheOpen = false;

            const bool validFull = (expectedTotal > 0 && cacheWritten == expectedTotal) ||
                                   (expectedTotal <= 0 && cacheWritten >= 2048);
            std::string newCommittedPath;
            const bool committedNow = spoolFile_.finishAndPromote(
                cacheOpt_.cache, cacheOpt_.cacheKey, cachePartPath, expectedTotal, newCommittedPath);

            std::lock_guard<std::mutex> lock(mutex_);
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
                    if (cacheOpen && curOffset != cacheWritten) {
                        lock.unlock();
                        abortCacheRecording();
                        lock.lock();
                        if (closing_) break;
                    } else if (!cacheOpen && curOffset > 0) {
                        cacheDisabled = true;
                    }
                } else if (eof_ || ioError_) {
                    setSpeedKBps(0);
                    spaceCv_.wait_for(lock, std::chrono::milliseconds(60));
                    continue;
                } else {
                    curOffset = (spoolActive_ && cacheOpen) ? cacheWritten : winEnd_;
                }
                myFetchGen = activeFetchGen_.load(std::memory_order_acquire);
                if (totalSize_ >= 0 && curOffset >= totalSize_) {
                    const std::int64_t finalTot = totalSize_;
                    if (cacheOpen) {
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
                const std::int64_t availEnd = spoolActive_ ? std::max(winEnd_, spoolWritten_) : winEnd_;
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
                        std::int64_t knownTot = -1;
                        {
                            std::lock_guard<std::mutex> lock(mutex_);
                            if (totalRangeSz > 0) {
                                totalSize_ = totalRangeSz;
                                expectedStreamEnd = totalRangeSz;
                            } else if (contentLen > 0) {
                                expectedStreamEnd = curOffset + contentLen;
                                if (totalSize_ < 0) totalSize_ = expectedStreamEnd;
                            }
                            knownTot = totalSize_;
                            if (!silentResume) setNetState(BgNetState::Buffering);
                        }
                        if (curOffset == 0 && !cacheDisabled) {
                            ensureCacheOpenAtZero(knownTot);
                        }
                        return true;
                    }
                    if (statusCode == 200) {
                        if (curOffset == 0) {
                            headerAccepted = true;
                            std::int64_t knownTot = -1;
                            {
                                std::lock_guard<std::mutex> lock(mutex_);
                                if (contentLen > 0) {
                                    totalSize_ = contentLen;
                                    expectedStreamEnd = contentLen;
                                }
                                knownTot = totalSize_;
                                setNetState(BgNetState::Buffering);
                            }
                            if (!cacheDisabled) {
                                ensureCacheOpenAtZero(knownTot);
                            }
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

                    // Mode A: Full-speed single-handle Spool-to-SD (NEVER stalls TCP socket AND NEVER blocks audio!)
                    if (cacheOpen && streamCursor == cacheWritten) {
                        if (spoolFile_.append(data, sz)) {
                            cacheWritten += static_cast<std::int64_t>(sz);
                            {
                                std::lock_guard<std::mutex> lock(mutex_);
                                if (closing_ || aborted() || seekRequested_ ||
                                    activeFetchGen_.load(std::memory_order_acquire) != myFetchGen) {
                                    return false;
                                }
                                spoolWritten_ = cacheWritten;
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
                                const std::int64_t availEnd = std::max(winEnd_, spoolWritten_);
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

            bool shouldBackoff = false;
            int backoffMs = 150;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (closing_) break;
                if (spoolActive_ && cacheOpen) {
                    spoolWritten_ = cacheWritten;
                    dataCv_.notify_all();
                }
                if (seekRequested_ || activeFetchGen_.load(std::memory_order_acquire) != myFetchGen) {
                    continue; // Seek immediately restarts at new target
                }

                const std::int64_t downloadedEnd = (spoolActive_ && cacheOpen) ? cacheWritten : winEnd_;
                const bool reachedEnd =
                    hitRangeEof ||
                    (totalSize_ > 0 && downloadedEnd >= totalSize_) ||
                    (expectedStreamEnd > 0 && downloadedEnd >= expectedStreamEnd) ||
                    (headerAccepted && receivedAny && totalSize_ < 0 && resp.error.empty());

                if (reachedEnd) {
                    if (hitRangeEof && totalSize_ < 0) totalSize_ = curOffset;
                    const std::int64_t finalSz = (totalSize_ > 0) ? totalSize_ : downloadedEnd;
                    if (cacheOpen) {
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
                const std::int64_t availEnd = spoolActive_ ? std::max(winEnd_, spoolWritten_) : winEnd_;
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

        if (cacheOpen) {
            spoolFile_.flush();
        }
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

    // Full-speed single-handle Spool-to-SD shared state (SharedSpoolFile eliminates Horizon TargetLocked!)
    SharedSpoolFile spoolFile_;
    bool spoolActive_ = false;
    bool spoolComplete_ = false;
    bool spoolCommitted_ = false;
    std::string spoolPath_;
    std::int64_t spoolWritten_ = 0;
    std::int64_t spoolFinalSize_ = 0;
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
    Ogg,       // Ogg Vorbis (stb_vorbis)
    Aac,       // ADTS AAC (FAAD2)
    M4aAac,    // ISOBMFF AAC (minimp4 + FAAD2)
    M4aAlac,   // ISOBMFF Apple Lossless (minimp4 + ALACDecoder)
    Opus,      // Ogg Opus (libopus)
    Aiff,      // AIFF/AIFC PCM (built-in)
};

inline std::uint16_t rdLE16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) | static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}
inline std::uint32_t rdLE32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
inline std::uint64_t rdLE64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(rdLE32(p)) | (static_cast<std::uint64_t>(rdLE32(p + 4)) << 32);
}
inline std::uint16_t rdBE16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) << 8) | static_cast<std::uint16_t>(p[1]);
}
inline std::uint32_t rdBE32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}
inline std::uint64_t rdBE64(const std::uint8_t* p) {
    return (static_cast<std::uint64_t>(rdBE32(p)) << 32) | static_cast<std::uint64_t>(rdBE32(p + 4));
}

// Random-access DemuxByteSource adapter over AsyncByteStream (safe: seeks before read).
class StreamDemuxSource final : public DemuxByteSource {
public:
    explicit StreamDemuxSource(AsyncByteStream* s) : s_(s) {}
    bool isAborted() const override { return !s_ || s_->aborted(); }
    std::size_t readAt(std::int64_t offset, std::uint8_t* dst, std::size_t len) override {
        if (!s_ || offset < 0 || !dst || len == 0) return 0;
        if (s_->tell() != offset && !s_->seek(offset, SEEK_SET)) return 0;
        return s_->read(dst, len);
    }
    std::int64_t size() const override { return s_ ? s_->totalSize() : -1; }
private:
    AsyncByteStream* s_ = nullptr;
};

// Buffered random-access adapter backing stb_vorbis callback I/O (FoliaNX patch).
struct StbVorbisIo {
    AsyncByteStream* s = nullptr;
    std::vector<std::uint8_t> buf;
    std::int64_t base = 0;
    std::size_t pos = 0;
    std::size_t len = 0;

    void reset(AsyncByteStream* stream) {
        s = stream;
        base = 0;
        pos = 0;
        len = 0;
        if (buf.size() != 32 * 1024) buf.resize(32 * 1024);
    }
    bool fill() {
        if (!s || s->aborted()) return false;
        base += static_cast<std::int64_t>(len);
        const std::int64_t total = s->totalSize();
        if (total >= 0 && base >= total) { pos = 0; len = 0; return false; }
        if (!s->seek(base, SEEK_SET)) { pos = 0; len = 0; return false; }
        const std::size_t got = s->read(buf.data(), buf.size());
        pos = 0;
        len = got;
        return got > 0;
    }
    int read(void* dst, int n) {
        if (!dst || n <= 0) return 0;
        auto* out = static_cast<std::uint8_t*>(dst);
        int done = 0;
        while (done < n) {
            if (pos >= len && !fill()) break;
            const std::size_t take = std::min<std::size_t>(static_cast<std::size_t>(n - done), len - pos);
            std::memcpy(out + done, buf.data() + pos, take);
            pos += take;
            done += static_cast<int>(take);
        }
        return done;
    }
    int seek(std::int64_t off, int origin) {
        if (!s) return 0;
        std::int64_t next = 0;
        if (origin == 0) {
            next = off;
        } else if (origin == 1) {
            next = base + static_cast<std::int64_t>(pos) + off;
        } else {
            const std::int64_t total = s->totalSize();
            if (total < 0) return 0;
            next = total + off;
        }
        if (next < 0) next = 0;
        if (next >= base && next <= base + static_cast<std::int64_t>(len)) {
            pos = static_cast<std::size_t>(next - base);
            return 1;
        }
        base = next;
        pos = 0;
        len = 0;
        return 1;
    }
    std::int64_t tell() const { return base + static_cast<std::int64_t>(pos); }

    static int cbRead(void* u, void* dst, int n) { return static_cast<StbVorbisIo*>(u)->read(dst, n); }
    static int cbSeek(void* u, stb_vorbis_int64 off, int origin) {
        return static_cast<StbVorbisIo*>(u)->seek(static_cast<std::int64_t>(off), origin);
    }
    static stb_vorbis_int64 cbTell(void* u) { return static_cast<stb_vorbis_int64>(static_cast<StbVorbisIo*>(u)->tell()); }
};

struct OggPage {
    std::uint8_t headerType = 0;
    std::int64_t granule = -1;
    std::uint32_t serial = 0;
    std::vector<std::uint8_t> lacing;
    std::vector<std::uint8_t> body;
};

bool readOggPage(BufferedSequentialReader& r, OggPage& pg) {
    for (;;) {
        int c = r.readByte();
        if (c < 0) return false;
        if (c != 'O') continue;
        std::uint8_t tag[3];
        if (!r.readBytes(tag, 3)) return false;
        if (tag[0] == 'g' && tag[1] == 'g' && tag[2] == 'S') break;
        r.seekRelative(-3);
    }
    std::uint8_t hdr[23];
    if (!r.readBytes(hdr, 23)) return false;
    pg.headerType = hdr[0];
    pg.granule = static_cast<std::int64_t>(rdLE64(hdr + 2));
    pg.serial = rdLE32(hdr + 10);
    const int nseg = hdr[22];
    pg.lacing.resize(static_cast<std::size_t>(nseg));
    if (nseg > 0 && !r.readBytes(pg.lacing.data(), static_cast<std::size_t>(nseg))) return false;
    std::size_t bodyLen = 0;
    for (std::uint8_t l : pg.lacing) bodyLen += l;
    pg.body.resize(bodyLen);
    if (bodyLen > 0 && !r.readBytes(pg.body.data(), bodyLen)) return false;
    return true;
}

// Streaming Ogg packet extractor (handles packets spanning pages and resync after seek).
struct OggPacketReader {
    BufferedSequentialReader* r = nullptr;
    OggPage page;
    bool havePage = false;
    std::size_t seg = 0;
    std::size_t bodyPos = 0;
    std::uint32_t serial = 0;
    bool serialSet = false;
    bool lastPacketAtPageEnd = false;
    std::int64_t lastPacketPageGranule = -1;

    void reset(BufferedSequentialReader* reader) {
        r = reader;
        havePage = false;
        seg = 0;
        bodyPos = 0;
        serial = 0;
        serialSet = false;
        page = OggPage{};
    }
    void seekAbsolute(std::int64_t off) {
        if (r) r->seekAbsolute(off);
        havePage = false;
        seg = 0;
        bodyPos = 0;
        page = OggPage{};
    }
    bool nextPage() {
        for (;;) {
            if (!r) return false;
            OggPage p;
            if (!readOggPage(*r, p)) { havePage = false; return false; }
            if (!serialSet) { serial = p.serial; serialSet = true; }
            if (p.serial != serial) continue;
            page = std::move(p);
            havePage = true;
            seg = 0;
            bodyPos = 0;
            return true;
        }
    }
    bool nextPacket(std::vector<std::uint8_t>& out) {
        out.clear();
        bool collecting = false;
        for (;;) {
            if (havePage && seg >= page.lacing.size()) {
                havePage = false;
            }
            if (!havePage) {
                if (!nextPage()) return false;
                if (((page.headerType & 0x01) != 0) && !collecting) {
                    // Continued packet with no start: discard its remaining segments
                    while (seg < page.lacing.size()) {
                        const std::uint8_t l = page.lacing[seg++];
                        bodyPos += l;
                        if (l < 255) break;
                    }
                }
                if (seg >= page.lacing.size()) { havePage = false; continue; }
            }
            if (bodyPos > page.body.size()) { havePage = false; return false; }
            const std::uint8_t l = page.lacing[seg++];
            if (bodyPos + l > page.body.size()) { havePage = false; return false; }
            out.insert(out.end(), page.body.begin() + static_cast<std::ptrdiff_t>(bodyPos),
                       page.body.begin() + static_cast<std::ptrdiff_t>(bodyPos + l));
            bodyPos += l;
            collecting = true;
            if (l < 255) {
                lastPacketAtPageEnd = (seg >= page.lacing.size());
                lastPacketPageGranule = page.granule;
                return true;
            }
        }
    }
};

int mp4OnRead(int64_t offset, void* buffer, size_t size, void* token) {
    AsyncByteStream* s = static_cast<AsyncByteStream*>(token);
    if (!s || !buffer || offset < 0) return -1;
    if (s->tell() != offset && !s->seek(offset, SEEK_SET)) return -1;
    auto* dst = static_cast<std::uint8_t*>(buffer);
    std::size_t done = 0;
    while (done < size) {
        const std::size_t got = s->read(dst + done, size - done);
        if (got == 0) break;
        done += got;
    }
    return done == size ? 0 : -1;
}

struct ActiveDecoder {
    CodecKind kind = CodecKind::None;
    AsyncByteStream stream;
    Mp3StreamBridge mp3Bridge{&stream, 0};
    drmp3 mp3{};
    drflac* flac = nullptr;
    drwav wav{};
    stb_vorbis* vorbis = nullptr;
    StbVorbisIo vorbisIo;
    stb_vorbis_io vorbisCb{};

    // AAC (FAAD2)
    NeAACDecHandle aac = nullptr;
    std::vector<std::uint8_t> aacBuf;
    std::size_t aacPos = 0;
    bool aacInputEof = false;
    int aacErrorCount = 0;

    // MP4 / M4A demux (minimp4)
    MP4D_demux_t mp4{};
    bool mp4Open = false;
    int mp4Track = -1;
    std::uint32_t mp4SampleCount = 0;
    std::uint32_t mp4NextSample = 0;
    std::uint64_t mp4PendingSkip = 0;
    std::vector<std::uint8_t> mp4FrameBuf;

    // ALAC
    std::unique_ptr<ALACDecoder> alac;
    int alacBitDepth = 16;
    std::uint32_t alacFrameLength = 4096;
    std::vector<std::uint8_t> alacOutBuf;

    // Ogg Opus
    std::unique_ptr<StreamDemuxSource> opusSrc;
    std::unique_ptr<BufferedSequentialReader> opusReader;
    OggPacketReader ogg;
    OpusDecoder* opusDec = nullptr;
    OpusMSDecoder* opusMsDec = nullptr;
    int opusChannels = 2;
    int opusPreSkip = 0;
    std::int64_t opusGranule = 0;
    std::int64_t opusOutputFloor = 0;
    std::int64_t opusTotalPcmFrames = -1;
    bool opusEof = false;
    bool opusNeedResumeSync = false;
    std::int64_t opusFirstAudioOffset = 0;
    std::vector<std::vector<std::uint8_t>> opusResumePackets;
    std::vector<float> opusDecodeBuf;

    // AIFF
    std::int64_t aiffDataStart = 0;
    std::int64_t aiffDataBytes = 0;
    int aiffBytesPerSample = 2;
    int aiffFloatBytes = 0;
    bool aiffBigEndian = true;
    std::uint64_t aiffTotalFrames = 0;
    std::vector<std::uint8_t> aiffRawBuf;

    // Pending PCM for streaming decoders (interleaved stereo float)
    std::vector<float> pcmPending;
    std::size_t pcmPendingPos = 0;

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
        if (aac) {
            NeAACDecClose(aac);
            aac = nullptr;
        }
        if (mp4Open) {
            MP4D_close(&mp4);
            std::memset(&mp4, 0, sizeof(mp4));
            mp4Open = false;
        }
        mp4Track = -1;
        mp4SampleCount = 0;
        mp4NextSample = 0;
        mp4PendingSkip = 0;
        mp4FrameBuf.clear();
        mp4FrameBuf.shrink_to_fit();
        alac.reset();
        if (opusDec) {
            opus_decoder_destroy(opusDec);
            opusDec = nullptr;
        }
        if (opusMsDec) {
            opus_multistream_decoder_destroy(opusMsDec);
            opusMsDec = nullptr;
        }
        ogg.reset(nullptr);
        opusReader.reset();
        opusSrc.reset();
        opusResumePackets.clear();
        opusDecodeBuf.clear();
        opusDecodeBuf.shrink_to_fit();
        opusEof = false;
        opusNeedResumeSync = false;
        opusGranule = 0;
        opusOutputFloor = 0;
        opusTotalPcmFrames = -1;
        opusPreSkip = 0;
        opusFirstAudioOffset = 0;
        aiffDataStart = 0;
        aiffDataBytes = 0;
        aiffBytesPerSample = 2;
        aiffFloatBytes = 0;
        aiffBigEndian = true;
        aiffTotalFrames = 0;
        aiffRawBuf.clear();
        aiffRawBuf.shrink_to_fit();
        pcmPending.clear();
        pcmPendingPos = 0;
        aacBuf.clear();
        aacBuf.shrink_to_fit();
        aacPos = 0;
        aacInputEof = false;
        aacErrorCount = 0;
        alacOutBuf.clear();
        alacOutBuf.shrink_to_fit();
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

        fallbackDurSec = fallbackDurSecArg;
        knownBitrateKbps = info.bitrateKbps;

        std::uint8_t magic[128]{};
        const std::size_t hdrLen = stream.peekHeader(magic, sizeof(magic));
        if (hdrLen < 4) {
            errOut = "音频流数据为空";
            close();
            return false;
        }

        // Compute ID3v2 prefix length (handled by container detection and MP3/AAC start offset).
        std::size_t id3Size = 0;
        if (hdrLen >= 10 && magic[0] == 'I' && magic[1] == 'D' && magic[2] == '3') {
            const std::int64_t id3Sz =
                ((static_cast<std::int64_t>(magic[6] & 0x7Fu) << 21) |
                 (static_cast<std::int64_t>(magic[7] & 0x7Fu) << 14) |
                 (static_cast<std::int64_t>(magic[8] & 0x7Fu) << 7)  |
                 static_cast<std::int64_t>(magic[9] & 0x7Fu)) + 10;
            if (id3Sz > 10 && id3Sz < 16 * 1024 * 1024) {
                id3Size = static_cast<std::size_t>(id3Sz);
            }
        }

        const AudioContainerKind ck = detectAudioContainer(magic, hdrLen);

        if (ck == AudioContainerKind::Flac) {
            flac = drflac_open(&flacOnRead, &flacOnSeek, &flacOnTell, &stream, nullptr);
            if (flac && flac->sampleRate > 0 && flac->channels > 0) {
                kind = CodecKind::Flac;
                sampleRate = static_cast<int>(flac->sampleRate);
                channels = static_cast<int>(flac->channels);
                totalSrcFrames = flac->totalPCMFrameCount;
                return true;
            }
            if (flac) { drflac_close(flac); flac = nullptr; }
            errOut = "FLAC 解码器初始化失败";
            close();
            return false;
        }
        if (ck == AudioContainerKind::Wav) {
            if (drwav_init(&wav, &wavOnRead, &wavOnSeek, &wavOnTell, &stream, nullptr) &&
                wav.sampleRate > 0 && wav.channels > 0) {
                kind = CodecKind::Wav;
                sampleRate = static_cast<int>(wav.sampleRate);
                channels = static_cast<int>(wav.channels);
                totalSrcFrames = wav.totalPCMFrameCount;
                return true;
            }
            errOut = "WAV 解码器初始化失败";
            close();
            return false;
        }
        if (ck == AudioContainerKind::OggVorbis) {
            vorbisIo.reset(&stream);
            vorbisCb.user = &vorbisIo;
            vorbisCb.read = &StbVorbisIo::cbRead;
            vorbisCb.seek = &StbVorbisIo::cbSeek;
            vorbisCb.tell = &StbVorbisIo::cbTell;
            vorbisCb.length = stream.totalSize();
            int err = 0;
            vorbis = stb_vorbis_open_callbacks(&vorbisCb, &err, nullptr);
            if (vorbis) {
                stb_vorbis_info vi = stb_vorbis_get_info(vorbis);
                if (vi.sample_rate > 0 && vi.channels > 0) {
                    kind = CodecKind::Ogg;
                    sampleRate = static_cast<int>(vi.sample_rate);
                    channels = vi.channels;
                    if (stream.totalSize() > 0) {
                        totalSrcFrames = stb_vorbis_stream_length_in_samples(vorbis);
                    } else if (fallbackDurSec > 0.5) {
                        totalSrcFrames = static_cast<std::uint64_t>(fallbackDurSec * sampleRate);
                    }
                    return true;
                }
                stb_vorbis_close(vorbis);
                vorbis = nullptr;
            }
            errOut = "OGG Vorbis 解码器初始化失败";
            close();
            return false;
        }
        if (ck == AudioContainerKind::OggOpus) {
            if (openOggOpus(errOut)) return true;
            close();
            return false;
        }
        if (ck == AudioContainerKind::M4aAac || ck == AudioContainerKind::M4aAlac ||
            (hdrLen >= 8 && std::memcmp(magic + 4, "ftyp", 4) == 0)) {
            if (openMp4(fallbackDurSecArg, errOut)) return true;
            close();
            return false;
        }
        if (ck == AudioContainerKind::AdtsAac) {
            stream.seek(static_cast<std::int64_t>(id3Size), SEEK_SET);
            aacBuf.clear();
            aacPos = 0;
            aacInputEof = false;
            if (!refillAacBuffer(8 * 1024) || aacBuf.empty()) {
                errOut = "AAC 音频流数据不足";
                close();
                return false;
            }
            aac = NeAACDecOpen();
            if (!aac) {
                errOut = "AAC 解码器内存不足";
                close();
                return false;
            }
            NeAACDecConfigurationPtr cfg = NeAACDecGetCurrentConfiguration(aac);
            if (cfg) {
                cfg->defObjectType = LC;
                cfg->defSampleRate = 44100;
                cfg->outputFormat = FAAD_FMT_FLOAT;
                cfg->downMatrix = 1;
                NeAACDecSetConfiguration(aac, cfg);
            }
            unsigned long sr = 0;
            unsigned char ch = 0;
            const long used = NeAACDecInit(aac, aacBuf.data(), static_cast<unsigned long>(aacBuf.size()), &sr, &ch);
            if (used < 0 || sr == 0 || ch == 0) {
                errOut = "AAC (ADTS) 头部解析失败";
                close();
                return false;
            }
            aacPos = static_cast<std::size_t>(used);
            sampleRate = static_cast<int>(sr);
            channels = static_cast<int>(ch);
            kind = CodecKind::Aac;
            NeAACDecPostSeekReset(aac, 1);
            const std::int64_t totalBytes = stream.totalSize();
            if (fallbackDurSec > 0.5) {
                totalSrcFrames = static_cast<std::uint64_t>(fallbackDurSec * sampleRate);
            } else if (totalBytes > static_cast<std::int64_t>(id3Size) + 4096 && knownBitrateKbps > 32) {
                const double estSec = (static_cast<double>(totalBytes - static_cast<std::int64_t>(id3Size)) * 8.0) /
                                      (static_cast<double>(knownBitrateKbps) * 1000.0);
                totalSrcFrames = static_cast<std::uint64_t>(estSec * sampleRate);
            }
            return true;
        }
        if (ck == AudioContainerKind::Aiff) {
            if (openAiff(errOut)) return true;
            close();
            return false;
        }
        if (!audioContainerKindIsSupported(ck) && ck != AudioContainerKind::Unknown) {
            errOut = std::string("暂不支持的音频格式（") + audioContainerKindName(ck) + "）";
            close();
            return false;
        }

        // Default / MP3 path (handles ID3v2 tags and raw MPEG frames)
        mp3AudioStartOffset = 0;
        if (id3Size > 0) {
            mp3AudioStartOffset = static_cast<std::int64_t>(id3Size);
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
        } else if (kind == CodecKind::Aac) {
            ok = seekAdtsAac(targetSec);
            actualFrame = targetFrame;
        } else if (kind == CodecKind::M4aAac || kind == CodecKind::M4aAlac) {
            ok = seekMp4(targetFrame);
            if (ok) {
                actualFrame = (targetFrame > mp4PendingSkip) ? (targetFrame - mp4PendingSkip) : 0;
            }
        } else if (kind == CodecKind::Opus) {
            ok = seekOggOpus(targetFrame);
            actualFrame = targetFrame;
        } else if (kind == CodecKind::Aiff) {
            const std::int64_t bpf = static_cast<std::int64_t>(channels) * static_cast<std::int64_t>(aiffBytesPerSample);
            if (bpf > 0 && aiffDataStart > 0) {
                std::int64_t off = static_cast<std::int64_t>(targetFrame) * bpf;
                if (aiffDataBytes > 0 && off > aiffDataBytes) off = aiffDataBytes - (aiffDataBytes % bpf);
                ok = stream.seek(aiffDataStart + off, SEEK_SET);
            }
        }
        if (ok) {
            decodedSrcFrames = actualFrame;
            srcChunkFrames = 0;
            srcCursor = 0.0;
            pcmPending.clear();
            pcmPendingPos = 0;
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
    static bool isStreamingCodec(CodecKind k) {
        return k == CodecKind::Aac || k == CodecKind::M4aAac || k == CodecKind::M4aAlac ||
               k == CodecKind::Opus || k == CodecKind::Aiff;
    }

    // ---------------- Ogg Vorbis / Ogg Opus helpers ----------------
    bool openOggOpus(std::string& errOut) {
        opusSrc = std::make_unique<StreamDemuxSource>(&stream);
        opusReader = std::make_unique<BufferedSequentialReader>(opusSrc.get());
        ogg.reset(opusReader.get());
        if (stream.tell() != 0 && !stream.seek(0, SEEK_SET)) {
            errOut = "Ogg Opus 音源定位失败";
            return false;
        }
        std::vector<std::uint8_t> pkt;
        if (!ogg.nextPacket(pkt)) {
            errOut = "Ogg Opus 音频流数据为空";
            return false;
        }
        if (pkt.size() < 19 || std::memcmp(pkt.data(), "OpusHead", 8) != 0) {
            errOut = "Ogg Opus 头部无效";
            return false;
        }
        const int version = pkt[8];
        const int ch = pkt[9];
        if (version > 15 || ch <= 0 || ch > 8) {
            errOut = "Ogg Opus 声道配置不支持";
            return false;
        }
        opusChannels = ch;
        opusPreSkip = static_cast<int>(rdLE16(pkt.data() + 10));
        const int mapFamily = pkt[18];
        int streams = 1, coupled = 1;
        std::vector<unsigned char> mapping(static_cast<std::size_t>(ch));
        if (mapFamily == 0) {
            streams = 1;
            coupled = (ch == 1) ? 0 : 1;
            for (int i = 0; i < ch; ++i) mapping[static_cast<std::size_t>(i)] = static_cast<unsigned char>(i);
        } else if (mapFamily == 1 && pkt.size() >= static_cast<std::size_t>(21 + ch)) {
            streams = pkt[19];
            coupled = pkt[20];
            for (int i = 0; i < ch; ++i) mapping[static_cast<std::size_t>(i)] = pkt[static_cast<std::size_t>(21 + i)];
        } else {
            errOut = "Ogg Opus 声道映射不支持";
            return false;
        }
        int opusErr = 0;
        if (mapFamily == 0 && streams == 1) {
            opusDec = opus_decoder_create(48000, ch, &opusErr);
            if (opusErr != OPUS_OK || !opusDec) {
                errOut = "Opus 解码器初始化失败";
                return false;
            }
        } else {
            opusMsDec = opus_multistream_decoder_create(48000, ch, streams, coupled, mapping.data(), &opusErr);
            if (opusErr != OPUS_OK || !opusMsDec) {
                errOut = "Opus 多声道解码器初始化失败";
                return false;
            }
        }
        // Read OpusTags packet (optional but standard)
        if (!ogg.nextPacket(pkt)) {
            errOut = "Ogg Opus 标签页缺失";
            return false;
        }
        opusFirstAudioOffset = opusReader->currentOffset();
        eaxtOpusProbeTags(pkt, opusFirstAudioOffset);
        const std::int64_t totalSize = stream.totalSize();
        if (totalSize > 0) {
            std::int64_t lastGranule = scanOggOpusLastGranule(ogg.serial);
            if (lastGranule > 0) {
                opusTotalPcmFrames = lastGranule - opusPreSkip;
                if (opusTotalPcmFrames < 0) opusTotalPcmFrames = 0;
                totalSrcFrames = static_cast<std::uint64_t>(opusTotalPcmFrames);
            }
        }
        if (totalSrcFrames == 0 && fallbackDurSec > 0.5) {
            totalSrcFrames = static_cast<std::uint64_t>(fallbackDurSec * 48000.0);
        }
        sampleRate = 48000;
        channels = 2; // engine output always stereo; Opus decoder handles channel count internally
        opusGranule = 0;
        opusOutputFloor = 0;
        opusEof = false;
        opusNeedResumeSync = false;
        kind = CodecKind::Opus;
        return true;
    }

    // OpusTags is a Vorbis-comment style packet; nothing to extract for playback.
    void eaxtOpusProbeTags(const std::vector<std::uint8_t>&, std::int64_t&) {}

    std::int64_t scanOggOpusLastGranule(std::uint32_t serial) {
        const std::int64_t total = stream.totalSize();
        if (total <= 0) return -1;
        const std::int64_t win = std::min<std::int64_t>(total, 65536);
        std::vector<std::uint8_t> buf(static_cast<std::size_t>(win));
        if (!stream.seek(total - win, SEEK_SET)) return -1;
        std::size_t got = 0;
        while (got < buf.size()) {
            const std::size_t n = stream.read(buf.data() + got, buf.size() - got);
            if (n == 0) break;
            got += n;
        }
        if (got < 27) return -1;
        std::int64_t lastG = -1;
        for (std::size_t i = 0; i + 27 <= got; ++i) {
            if (buf[i] != 'O' || buf[i + 1] != 'g' || buf[i + 2] != 'g' || buf[i + 3] != 'S') continue;
            if (buf[i + 4] != 0) continue;
            if (rdLE32(buf.data() + i + 14) != serial) continue;
            const int nseg = buf[i + 26];
            if (i + 27 + static_cast<std::size_t>(nseg) > got) break;
            const std::int64_t g = static_cast<std::int64_t>(rdLE64(buf.data() + i + 6));
            if (g >= 0 && g < (static_cast<std::int64_t>(1) << 50)) lastG = std::max(lastG, g);
        }
        return lastG;
    }

    // Probe forward from `from` for a fresh (non-continued) Ogg page of the Opus stream.
    bool probeOggOpusPage(std::int64_t from, std::int64_t& pageOff, std::int64_t& granule) {
        const std::int64_t total = stream.totalSize();
        if (total <= 0) return false;
        for (int attempt = 0; attempt < 4; ++attempt) {
            const std::int64_t base = from + static_cast<std::int64_t>(attempt) * 65536;
            if (base >= total - 27) return false;
            const std::int64_t win = std::min<std::int64_t>(65536, total - base);
            std::vector<std::uint8_t> buf(static_cast<std::size_t>(win));
            if (!stream.seek(base, SEEK_SET)) return false;
            std::size_t got = 0;
            while (got < buf.size()) {
                const std::size_t n = stream.read(buf.data() + got, buf.size() - got);
                if (n == 0) break;
                got += n;
            }
            if (got < 27) return false;
            for (std::size_t i = 0; i + 27 <= got; ++i) {
                if (buf[i] != 'O' || buf[i + 1] != 'g' || buf[i + 2] != 'g' || buf[i + 3] != 'S') continue;
                if (buf[i + 4] != 0) continue;
                if ((buf[i + 5] & 0x01) != 0) continue; // must start a fresh packet
                if (rdLE32(buf.data() + i + 14) != ogg.serial) continue;
                const int nseg = buf[i + 26];
                if (i + 27 + static_cast<std::size_t>(nseg) > got) continue;
                const std::int64_t g = static_cast<std::int64_t>(rdLE64(buf.data() + i + 6));
                if (g < 0) continue;
                pageOff = base + static_cast<std::int64_t>(i);
                granule = g;
                return true;
            }
        }
        return false;
    }

    bool seekOggOpus(std::uint64_t targetFrame) {
        if (!ogg.r || !opusReader) return false;
        const std::int64_t targetGranule = static_cast<std::int64_t>(targetFrame) + opusPreSkip;
        const std::int64_t size = stream.totalSize();
        std::int64_t bestOff = opusFirstAudioOffset;
        if (size > 0 && opusFirstAudioOffset < size) {
            std::int64_t lo = opusFirstAudioOffset;
            std::int64_t hi = size;
            int iter = 0;
            while (hi - lo > 32768 && iter++ < 40) {
                const std::int64_t mid = lo + (hi - lo) / 2;
                std::int64_t off = -1, g = -1;
                if (!probeOggOpusPage(mid, off, g)) {
                    hi = mid;
                    continue;
                }
                if (g <= targetGranule) {
                    bestOff = off;
                    lo = off + 1;
                } else {
                    hi = off;
                }
            }
        }
        ogg.seekAbsolute(bestOff);
        if (opusDec) opus_decoder_ctl(opusDec, OPUS_RESET_STATE);
        if (opusMsDec) opus_multistream_decoder_ctl(opusMsDec, OPUS_RESET_STATE);
        opusOutputFloor = static_cast<std::int64_t>(targetFrame);
        opusEof = false;
        opusNeedResumeSync = true;
        opusResumePackets.clear();
        return true;
    }

    bool decodeOpusPacket(const std::vector<std::uint8_t>& pkt) {
        if (!opusDec && !opusMsDec) return false;
        if (pkt.empty()) return false;
        constexpr int kMaxFrames = 5760;
        const int ch = std::max(1, opusChannels);
        opusDecodeBuf.resize(static_cast<std::size_t>(kMaxFrames) * static_cast<std::size_t>(ch));
        int n = 0;
        if (opusMsDec) {
            n = opus_multistream_decode_float(opusMsDec, pkt.data(), static_cast<opus_int32>(pkt.size()),
                                              opusDecodeBuf.data(), kMaxFrames, 0);
        } else {
            n = opus_decode_float(opusDec, pkt.data(), static_cast<opus_int32>(pkt.size()),
                                  opusDecodeBuf.data(), kMaxFrames, 0);
        }
        if (n <= 0) return false;
        const std::int64_t base = opusGranule;
        const std::int64_t endG = base + n;
        std::int64_t first = std::max<std::int64_t>(base, static_cast<std::int64_t>(opusPreSkip) + opusOutputFloor);
        if (first < 0) first = 0;
        std::int64_t last = endG;
        if (opusTotalPcmFrames >= 0) {
            const std::int64_t limitG = opusTotalPcmFrames + opusPreSkip;
            if (last > limitG) last = limitG;
        }
        bool produced = false;
        if (last > first) {
            const std::size_t startFrame = static_cast<std::size_t>(first - base);
            const std::size_t count = static_cast<std::size_t>(last - first);
            appendInterleavedToPending(opusDecodeBuf.data() + startFrame * static_cast<std::size_t>(ch), ch, count);
            produced = true;
        }
        opusGranule = endG;
        if (opusTotalPcmFrames >= 0 && opusGranule >= opusTotalPcmFrames + opusPreSkip) opusEof = true;
        return produced;
    }

    bool decodeNextOggOpus() {
        if (opusEof) return false;
        for (;;) {
            std::vector<std::uint8_t> pkt;
            if (!ogg.nextPacket(pkt)) return false;
            if (pkt.empty()) continue;
            if (opusNeedResumeSync) {
                opusResumePackets.push_back(std::move(pkt));
                std::int64_t sum = 0;
                for (const auto& p : opusResumePackets) {
                    const int nb = opus_packet_get_nb_samples(p.data(), static_cast<opus_int32>(p.size()), 48000);
                    if (nb > 0) sum += nb;
                }
                if (ogg.lastPacketAtPageEnd && ogg.lastPacketPageGranule >= 0) {
                    opusGranule = ogg.lastPacketPageGranule - sum;
                    if (opusGranule < 0) opusGranule = 0;
                    opusNeedResumeSync = false;
                    bool any = false;
                    for (const auto& p : opusResumePackets) {
                        if (opusEof) break;
                        any |= decodeOpusPacket(p);
                    }
                    opusResumePackets.clear();
                    if (any) return true;
                }
                continue;
            }
            if (decodeOpusPacket(pkt)) return true;
            if (opusEof) return false;
        }
    }

    // ---------------- MP4 / M4A (AAC & ALAC) helper ----------------
    std::uint64_t mp4SamplePcmStart(std::uint32_t i) const {
        if (mp4Track < 0) return 0;
        const MP4D_track_t& tr = mp4.track[mp4Track];
        if (tr.timestamp && i < tr.timestamp_count && tr.timescale > 0 && sampleRate > 0) {
            return (static_cast<std::uint64_t>(tr.timestamp[i]) * static_cast<std::uint64_t>(sampleRate)) / tr.timescale;
        }
        if (mp4SampleCount > 0 && totalSrcFrames > 0) {
            return (static_cast<std::uint64_t>(i) * totalSrcFrames) / mp4SampleCount;
        }
        const std::uint64_t per = (kind == CodecKind::M4aAlac && alacFrameLength > 0)
            ? static_cast<std::uint64_t>(alacFrameLength)
            : static_cast<std::uint64_t>(1024);
        return static_cast<std::uint64_t>(i) * per;
    }

    std::uint32_t mp4FindSample(std::uint64_t targetFrame) const {
        std::uint32_t lo = 0, hi = mp4SampleCount;
        while (lo < hi) {
            const std::uint32_t mid = lo + (hi - lo) / 2;
            if (mp4SamplePcmStart(mid) <= targetFrame) lo = mid + 1;
            else hi = mid;
        }
        return lo == 0 ? 0 : lo - 1;
    }

    bool seekMp4(std::uint64_t targetFrame) {
        if (!mp4Open || mp4Track < 0 || mp4SampleCount == 0) return false;
        const std::uint32_t idx = mp4FindSample(targetFrame);
        const std::uint64_t startFrame = mp4SamplePcmStart(idx);
        mp4NextSample = idx;
        mp4PendingSkip = (targetFrame > startFrame) ? (targetFrame - startFrame) : 0;
        if (kind == CodecKind::M4aAac && aac) {
            NeAACDecPostSeekReset(aac, -1);
        }
        return true;
    }

    bool openMp4(double fallbackDur, std::string& errOut) {
        std::memset(&mp4, 0, sizeof(mp4));
        std::int64_t fileSize = stream.totalSize();
        if (fileSize <= 0) fileSize = static_cast<std::int64_t>(1) << 60;
        if (stream.tell() != 0 && !stream.seek(0, SEEK_SET)) {
            errOut = "M4A/MP4 音源定位失败";
            return false;
        }
        if (!MP4D_open(&mp4, &mp4OnRead, &stream, fileSize)) {
            errOut = "M4A/MP4 封装解析失败";
            return false;
        }
        mp4Open = true;
        mp4Track = -1;
        for (unsigned i = 0; i < mp4.track_count; ++i) {
            const auto& tr = mp4.track[i];
            if (tr.sample_entry == static_cast<unsigned>(BOX_alac) || tr.sample_entry == static_cast<unsigned>(BOX_mp4a)) {
                mp4Track = static_cast<int>(i);
                break;
            }
        }
        if (mp4Track < 0) {
            for (unsigned i = 0; i < mp4.track_count; ++i) {
                if (mp4.track[i].handler_type == MP4D_HANDLER_TYPE_SOUN) {
                    mp4Track = static_cast<int>(i);
                    break;
                }
            }
        }
        if (mp4Track < 0) {
            errOut = "M4A 中未找到音频轨";
            return false;
        }
        MP4D_track_t& tr = mp4.track[mp4Track];
        mp4SampleCount = tr.sample_count;
        if (mp4SampleCount == 0) {
            errOut = "M4A 音频轨为空";
            return false;
        }
        mp4NextSample = 0;
        mp4PendingSkip = 0;
        const bool isAlac = (tr.sample_entry == static_cast<unsigned>(BOX_alac)) ||
                            (tr.sample_entry != static_cast<unsigned>(BOX_mp4a) && tr.dsi && tr.dsi_bytes == 24);
        if (isAlac) {
            if (!tr.dsi || tr.dsi_bytes < 24) {
                errOut = "ALAC 解码配置缺失";
                return false;
            }
            alac = std::make_unique<ALACDecoder>();
            if (alac->Init(tr.dsi, tr.dsi_bytes) != 0) {
                errOut = "ALAC 解码器初始化失败";
                return false;
            }
            alacBitDepth = alac->mConfig.bitDepth;
            alacFrameLength = alac->mConfig.frameLength > 0 ? alac->mConfig.frameLength : 4096;
            sampleRate = static_cast<int>(alac->mConfig.sampleRate);
            channels = std::max(1, static_cast<int>(alac->mConfig.numChannels));
            if (sampleRate <= 0) {
                errOut = "ALAC 采样率无效";
                return false;
            }
            kind = CodecKind::M4aAlac;
        } else {
            if (!tr.dsi || tr.dsi_bytes < 2) {
                errOut = "M4A AAC 解码配置缺失";
                return false;
            }
            aac = NeAACDecOpen();
            if (!aac) {
                errOut = "AAC 解码器内存不足";
                return false;
            }
            NeAACDecConfigurationPtr cfg = NeAACDecGetCurrentConfiguration(aac);
            if (cfg) {
                cfg->defObjectType = LC;
                cfg->defSampleRate = 44100;
                cfg->outputFormat = FAAD_FMT_FLOAT;
                cfg->downMatrix = 1;
                NeAACDecSetConfiguration(aac, cfg);
            }
            unsigned long sr = 0;
            unsigned char ch = 0;
            if (NeAACDecInit2(aac, tr.dsi, tr.dsi_bytes, &sr, &ch) != 0 || sr == 0 || ch == 0) {
                errOut = "AAC 解码器初始化失败（AudioSpecificConfig 无效）";
                return false;
            }
            sampleRate = static_cast<int>(sr);
            channels = static_cast<int>(ch);
            kind = CodecKind::M4aAac;
        }
        std::uint64_t dur = (static_cast<std::uint64_t>(tr.duration_hi) << 32) | tr.duration_lo;
        if (tr.timescale > 0 && dur > 0 && sampleRate > 0) {
            totalSrcFrames = static_cast<std::uint64_t>(
                (static_cast<double>(dur) / static_cast<double>(tr.timescale)) * static_cast<double>(sampleRate) + 0.5);
        } else if (fallbackDur > 0.5 && sampleRate > 0) {
            totalSrcFrames = static_cast<std::uint64_t>(fallbackDur * sampleRate);
        }
        return true;
    }

    bool decodeAlacSample(std::uint8_t* data, std::size_t len) {
        if (!alac) return false;
        BitBuffer bb;
        BitBufferInit(&bb, data, static_cast<uint32_t>(len));
        const std::uint32_t frameLen = alacFrameLength > 0 ? alacFrameLength : 4096;
        const int ch = std::max(1, channels);
        const std::size_t bytesPerSample = (alacBitDepth <= 16) ? 2 : (alacBitDepth <= 24 ? 3 : 4);
        const std::size_t need = static_cast<std::size_t>(frameLen) * static_cast<std::size_t>(ch) * bytesPerSample;
        if (alacOutBuf.size() < need) alacOutBuf.resize(need);
        uint32_t outSamples = 0;
        const int32_t st = alac->Decode(&bb, alacOutBuf.data(), frameLen, static_cast<uint32_t>(ch), &outSamples);
        if (st != 0 || outSamples == 0) return true;
        const std::size_t n = std::min<std::size_t>(outSamples, frameLen);
        std::size_t skip = 0;
        if (mp4PendingSkip > 0) {
            skip = static_cast<std::size_t>(std::min<std::uint64_t>(mp4PendingSkip, n));
            mp4PendingSkip -= skip;
        }
        const std::size_t outFrames = n - skip;
        if (outFrames == 0) return true;
        if (alacBitDepth <= 16) {
            const auto* p = reinterpret_cast<const int16_t*>(alacOutBuf.data());
            for (std::size_t i = 0; i < outFrames; ++i) {
                const std::int16_t* f = p + (skip + i) * static_cast<std::size_t>(ch);
                const float l = static_cast<float>(f[0]) / 32768.0f;
                const float r = (ch >= 2) ? static_cast<float>(f[1]) / 32768.0f : l;
                pcmPending.push_back(l);
                pcmPending.push_back(r);
            }
        } else if (alacBitDepth <= 24) {
            const std::uint8_t* base = alacOutBuf.data();
            for (std::size_t i = 0; i < outFrames; ++i) {
                const std::uint8_t* f = base + (skip + i) * static_cast<std::size_t>(ch) * 3;
                const std::uint32_t u0 = static_cast<std::uint32_t>(f[0]) | (static_cast<std::uint32_t>(f[1]) << 8) | (static_cast<std::uint32_t>(f[2]) << 16);
                const std::int32_t s0 = static_cast<std::int32_t>(u0 << 8) >> 8;
                const float l = static_cast<float>(s0) / 8388608.0f;
                float r = l;
                if (ch >= 2) {
                    const std::uint32_t u1 = static_cast<std::uint32_t>(f[3]) | (static_cast<std::uint32_t>(f[4]) << 8) | (static_cast<std::uint32_t>(f[5]) << 16);
                    const std::int32_t s1 = static_cast<std::int32_t>(u1 << 8) >> 8;
                    r = static_cast<float>(s1) / 8388608.0f;
                }
                pcmPending.push_back(l);
                pcmPending.push_back(r);
            }
        } else {
            const auto* p = reinterpret_cast<const int32_t*>(alacOutBuf.data());
            for (std::size_t i = 0; i < outFrames; ++i) {
                const std::int32_t* f = p + (skip + i) * static_cast<std::size_t>(ch);
                const float l = static_cast<float>(static_cast<double>(f[0]) / 2147483648.0);
                const float r = (ch >= 2) ? static_cast<float>(static_cast<double>(f[1]) / 2147483648.0) : l;
                pcmPending.push_back(l);
                pcmPending.push_back(r);
            }
        }
        return true;
    }

    bool decodeM4aAacSample(std::uint8_t* data, std::size_t len) {
        if (!aac) return false;
        NeAACDecFrameInfo info{};
        void* pcm = NeAACDecDecode(aac, &info, data, static_cast<unsigned long>(len));
        if (info.error > 0) {
            ++aacErrorCount;
            return aacErrorCount < 128;
        }
        aacErrorCount = 0;
        if (!pcm || info.samples == 0) return true;
        const int ch = static_cast<int>(info.channels);
        if (ch <= 0) return true;
        const std::size_t total = static_cast<std::size_t>(info.samples);
        const std::size_t frames = total / static_cast<std::size_t>(ch);
        if (frames == 0) return true;
        const float* f = static_cast<const float*>(pcm);
        std::size_t skip = 0;
        if (mp4PendingSkip > 0) {
            skip = static_cast<std::size_t>(std::min<std::uint64_t>(mp4PendingSkip, frames));
            mp4PendingSkip -= skip;
        }
        if (skip < frames) appendInterleavedToPending(f + skip * static_cast<std::size_t>(ch), ch, frames - skip);
        if (info.samplerate > 0 && static_cast<int>(info.samplerate) != sampleRate) {
            sampleRate = static_cast<int>(info.samplerate);
        }
        return true;
    }

    bool decodeNextMp4() {
        if (!mp4Open || mp4Track < 0 || mp4NextSample >= mp4SampleCount) return false;
        unsigned frameBytes = 0, dts = 0, pts = 0, duration = 0;
        int isSync = 0;
        const auto off = MP4D_frame_offset(&mp4, static_cast<unsigned>(mp4Track), mp4NextSample,
                                           &frameBytes, &dts, &pts, &duration, &isSync);
        ++mp4NextSample;
        if (frameBytes == 0 || frameBytes > 8u * 1024u * 1024u) return true;
        mp4FrameBuf.resize(frameBytes);
        if (stream.tell() != static_cast<std::int64_t>(off) && !stream.seek(static_cast<std::int64_t>(off), SEEK_SET)) return false;
        std::size_t got = 0;
        while (got < frameBytes) {
            const std::size_t n = stream.read(mp4FrameBuf.data() + got, frameBytes - got);
            if (n == 0) break;
            got += n;
        }
        if (got < frameBytes) return false;
        if (kind == CodecKind::M4aAlac) return decodeAlacSample(mp4FrameBuf.data(), frameBytes);
        return decodeM4aAacSample(mp4FrameBuf.data(), frameBytes);
    }

    // ---------------- AAC ADTS helpers ----------------
    bool refillAacBuffer(std::size_t want) {
        if (aacPos > 0) {
            const std::size_t rem = aacBuf.size() - aacPos;
            if (rem > 0) std::memmove(aacBuf.data(), aacBuf.data() + aacPos, rem);
            aacBuf.resize(rem);
            aacPos = 0;
        }
        while (aacBuf.size() < want && !aacInputEof) {
            const std::size_t old = aacBuf.size();
            constexpr std::size_t kStep = 16 * 1024;
            aacBuf.resize(old + kStep);
            const std::size_t got = stream.read(aacBuf.data() + old, kStep);
            aacBuf.resize(old + got);
            if (got == 0) {
                aacInputEof = true;
                break;
            }
        }
        return aacBuf.size() > aacPos;
    }

    bool decodeNextAdtsAac() {
        if (!aac) return false;
        refillAacBuffer(8 * 1024);
        if (aacBuf.size() <= aacPos) return false;
        unsigned char* ptr = aacBuf.data() + aacPos;
        const unsigned long avail = static_cast<unsigned long>(aacBuf.size() - aacPos);
        NeAACDecFrameInfo info{};
        void* pcm = NeAACDecDecode(aac, &info, ptr, avail);
        std::size_t consumed = static_cast<std::size_t>(info.bytesconsumed);
        if (info.error > 0) {
            ++aacErrorCount;
            if (aacErrorCount > 256) return false;
            if (consumed == 0) consumed = 1;
            if (consumed > avail) consumed = avail;
            aacPos += consumed;
            return true;
        }
        aacErrorCount = 0;
        if (consumed == 0) consumed = 1;
        if (consumed > avail) consumed = avail;
        aacPos += consumed;
        if (!pcm || info.samples == 0) return true;
        const int ch = static_cast<int>(info.channels);
        if (ch <= 0) return true;
        const std::size_t frames = static_cast<std::size_t>(info.samples) / static_cast<std::size_t>(ch);
        if (frames > 0) {
            if (info.samplerate > 0 && static_cast<int>(info.samplerate) != sampleRate) {
                sampleRate = static_cast<int>(info.samplerate);
            }
            appendInterleavedToPending(static_cast<const float*>(pcm), ch, frames);
        }
        return true;
    }

    bool seekAdtsAac(double targetSec) {
        if (!aac) return false;
        const std::int64_t totalBytes = stream.totalSize();
        std::int64_t est = 0;
        if (totalBytes > 0) {
            const double totalDur = durationSec(fallbackDurSec);
            if (totalDur > 1.0) {
                est = static_cast<std::int64_t>(std::clamp(targetSec / totalDur, 0.0, 0.99) * static_cast<double>(totalBytes));
            } else if (knownBitrateKbps > 32) {
                est = static_cast<std::int64_t>(targetSec * static_cast<double>(knownBitrateKbps) * 125.0);
                if (est > totalBytes - 16384) est = std::max<std::int64_t>(0, totalBytes - 16384);
            }
        }
        if (targetSec <= 0.1) est = 0;
        auto tryAt = [&](std::int64_t byteOff) -> bool {
            if (!stream.seek(byteOff, SEEK_SET)) return false;
            std::vector<std::uint8_t> probe(8 * 1024);
            std::size_t got = 0;
            while (got < probe.size()) {
                const std::size_t n = stream.read(probe.data() + got, probe.size() - got);
                if (n == 0) break;
                got += n;
            }
            std::size_t found = static_cast<std::size_t>(-1);
            for (std::size_t i = 0; i + 7 <= got; ++i) {
                if (probe[i] != 0xFF || (probe[i + 1] & 0xF6) != 0xF0) continue;
                const unsigned sfIdx = (probe[i + 2] >> 2) & 0x0F;
                const unsigned chanCfg = ((probe[i + 2] & 0x01) << 2) | ((probe[i + 3] >> 6) & 0x03);
                if (sfIdx > 12 || chanCfg == 0 || chanCfg > 7) continue;
                const std::size_t frameLen = ((static_cast<std::size_t>(probe[i + 3] & 0x03)) << 11) |
                                             (static_cast<std::size_t>(probe[i + 4]) << 3) |
                                             ((probe[i + 5] >> 5) & 0x07);
                if (frameLen < 7) continue;
                if (i + frameLen + 2 <= got) {
                    if (probe[i + frameLen] != 0xFF || (probe[i + frameLen + 1] & 0xF6) != 0xF0) continue;
                }
                found = i;
                break;
            }
            if (found == static_cast<std::size_t>(-1)) return false;
            if (!stream.seek(byteOff + static_cast<std::int64_t>(found), SEEK_SET)) return false;
            aacBuf.clear();
            aacPos = 0;
            aacInputEof = false;
            aacErrorCount = 0;
            NeAACDecPostSeekReset(aac, -1);
            return true;
        };
        if (tryAt(est)) return true;
        if (est > 0 && tryAt(std::max<std::int64_t>(0, est - 32768))) return true;
        if (est > 0 && tryAt(0)) return false; // restarted from beginning; caller sees position snap back
        return false;
    }

    // ---------------- AIFF helper ----------------
    bool openAiff(std::string& errOut) {
        if (stream.tell() != 0 && !stream.seek(0, SEEK_SET)) {
            errOut = "AIFF 音源定位失败";
            return false;
        }
        std::uint8_t form[12];
        if (!readStreamExact(form, 12)) {
            errOut = "AIFF 头部读取失败";
            return false;
        }
        if (std::memcmp(form, "FORM", 4) != 0 || (std::memcmp(form + 8, "AIFF", 4) != 0 && std::memcmp(form + 8, "AIFC", 4) != 0)) {
            errOut = "AIFF 头部无效";
            return false;
        }
        const bool aifc = (std::memcmp(form + 8, "AIFC", 4) == 0);
        std::uint32_t commChannels = 0;
        std::uint32_t commFrames = 0;
        std::uint32_t commBits = 0;
        double commRate = 0.0;
        bool haveComm = false;
        std::int64_t dataStart = 0;
        std::int64_t dataBytes = 0;
        for (int guard = 0; guard < 64; ++guard) {
            const std::int64_t chunkPos = stream.tell();
            std::uint8_t ch[8];
            if (!readStreamExact(ch, 8)) break;
            const std::uint32_t csz = rdBE32(ch + 4);
            if (std::memcmp(ch, "COMM", 4) == 0 && csz >= 18) {
                std::vector<std::uint8_t> buf(std::min<std::uint32_t>(csz, 64), 0);
                if (!readStreamExact(buf.data(), buf.size())) break;
                commChannels = rdBE16(buf.data());
                commFrames = rdBE32(buf.data() + 2);
                commBits = rdBE16(buf.data() + 6);
                const std::uint16_t exp = static_cast<std::uint16_t>(((buf[8] & 0x7F) << 8) | buf[9]);
                const std::uint64_t mant = rdBE64(buf.data() + 10);
                if (exp == 0 && mant == 0) commRate = 0.0;
                else commRate = std::ldexp(static_cast<double>(mant), static_cast<int>(exp) - 16383 - 63);
                if (aifc && csz >= 22 && buf.size() >= 22) {
                    const std::uint8_t* comp = buf.data() + 18;
                    if (std::memcmp(comp, "sowt", 4) == 0) {
                        aiffBigEndian = false;
                    } else if (std::memcmp(comp, "NONE", 4) == 0 || std::memcmp(comp, "twos", 4) == 0) {
                        aiffBigEndian = true;
                    } else if (std::memcmp(comp, "fl32", 4) == 0 || std::memcmp(comp, "FL32", 4) == 0) {
                        aiffFloatBytes = 4;
                        aiffBigEndian = true;
                    } else if (std::memcmp(comp, "fl64", 4) == 0 || std::memcmp(comp, "FL64", 4) == 0) {
                        aiffFloatBytes = 8;
                        aiffBigEndian = true;
                    } else if (std::memcmp(comp, "in24", 4) == 0) {
                        commBits = 24;
                        aiffBigEndian = true;
                    } else if (std::memcmp(comp, "in32", 4) == 0) {
                        commBits = 32;
                        aiffBigEndian = true;
                    } else {
                        errOut = "不支持的 AIFF 压缩编码";
                        return false;
                    }
                }
                haveComm = true;
            } else if (std::memcmp(ch, "SSND", 4) == 0 && csz >= 8) {
                std::uint8_t ss[8];
                if (!readStreamExact(ss, 8)) break;
                const std::uint32_t off = rdBE32(ss);
                dataStart = chunkPos + 8 + 8 + static_cast<std::int64_t>(off);
                dataBytes = static_cast<std::int64_t>(csz) - 8 - static_cast<std::int64_t>(off);
                if (dataBytes < 0) dataBytes = 0;
                break;
            }
            if (csz > 0x7FFFFFFFu) break;
            const std::int64_t nextPos = chunkPos + 8 + static_cast<std::int64_t>(csz) + static_cast<std::int64_t>(csz & 1u);
            if (!stream.seek(nextPos, SEEK_SET)) break;
        }
        if (!haveComm || !commChannels || commChannels > 8 || commBits == 0 || commBits > 64 || commRate <= 0.0 || dataStart <= 0) {
            errOut = "AIFF 头信息不完整";
            return false;
        }
        if (!aifc) aiffBigEndian = true;
        aiffBytesPerSample = aiffFloatBytes > 0 ? aiffFloatBytes : static_cast<int>((commBits + 7) / 8);
        if (!aiffFloatBytes && aiffBytesPerSample != 1 && aiffBytesPerSample != 2 && aiffBytesPerSample != 3 && aiffBytesPerSample != 4) {
            errOut = "不支持的 AIFF 位深";
            return false;
        }
        aiffDataStart = dataStart;
        aiffDataBytes = dataBytes;
        sampleRate = static_cast<int>(commRate + 0.5);
        channels = static_cast<int>(commChannels);
        if (commFrames == 0 && dataBytes > 0) {
            const std::int64_t bpf = static_cast<std::int64_t>(channels) * static_cast<std::int64_t>(aiffBytesPerSample);
            commFrames = static_cast<std::uint32_t>(bpf > 0 ? dataBytes / bpf : 0);
        }
        aiffTotalFrames = commFrames;
        totalSrcFrames = commFrames;
        if (sampleRate <= 0) {
            errOut = "AIFF 采样率无效";
            return false;
        }
        kind = CodecKind::Aiff;
        if (!stream.seek(aiffDataStart, SEEK_SET)) {
            errOut = "AIFF 音频数据定位失败";
            return false;
        }
        return true;
    }

    bool readStreamExact(std::uint8_t* dst, std::size_t n) {
        std::size_t got = 0;
        while (got < n) {
            const std::size_t r = stream.read(dst + got, n - got);
            if (r == 0) return false;
            got += r;
        }
        return true;
    }

    bool decodeNextAiff() {
        if (channels <= 0 || aiffBytesPerSample <= 0) return false;
        const std::size_t bpf = static_cast<std::size_t>(channels) * static_cast<std::size_t>(aiffBytesPerSample);
        constexpr std::size_t kFrames = 1024;
        const std::size_t want = kFrames * bpf;
        if (aiffRawBuf.size() != want) aiffRawBuf.resize(want);
        std::size_t got = 0;
        while (got < want) {
            const std::size_t n = stream.read(aiffRawBuf.data() + got, want - got);
            if (n == 0) break;
            got += n;
        }
        const std::size_t frames = got / bpf;
        if (frames == 0) return false;
        const int ch = channels;
        const std::size_t bps = static_cast<std::size_t>(aiffBytesPerSample);
        const std::uint8_t* raw = aiffRawBuf.data();
        for (std::size_t i = 0; i < frames; ++i) {
            float l = 0.0f, r = 0.0f;
            for (int c = 0; c < ch; ++c) {
                const std::uint8_t* p = raw + (i * static_cast<std::size_t>(ch) + static_cast<std::size_t>(c)) * bps;
                float v = 0.0f;
                if (aiffFloatBytes == 4) {
                    const std::uint32_t u = rdBE32(p);
                    float f = 0.0f;
                    std::memcpy(&f, &u, 4);
                    v = f;
                } else if (aiffFloatBytes == 8) {
                    const std::uint64_t u = rdBE64(p);
                    double d = 0.0;
                    std::memcpy(&d, &u, 8);
                    v = static_cast<float>(d);
                } else if (bps == 1) {
                    v = static_cast<float>(static_cast<int8_t>(p[0])) / 128.0f;
                } else if (bps == 2) {
                    const std::uint16_t u = aiffBigEndian ? rdBE16(p) : rdLE16(p);
                    v = static_cast<float>(static_cast<int16_t>(u)) / 32768.0f;
                } else if (bps == 3) {
                    const std::uint32_t u = aiffBigEndian
                        ? ((static_cast<std::uint32_t>(p[0]) << 16) | (static_cast<std::uint32_t>(p[1]) << 8) | static_cast<std::uint32_t>(p[2]))
                        : (static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16));
                    const std::int32_t s = static_cast<std::int32_t>(u << 8) >> 8;
                    v = static_cast<float>(s) / 8388608.0f;
                } else if (bps == 4) {
                    const std::uint32_t u = aiffBigEndian ? rdBE32(p) : rdLE32(p);
                    v = static_cast<float>(static_cast<double>(static_cast<std::int32_t>(u)) / 2147483648.0);
                }
                if (c == 0) l = v;
                else if (c == 1) r = v;
            }
            if (ch == 1) r = l;
            pcmPending.push_back(l);
            pcmPending.push_back(r);
        }
        return true;
    }

    // ---------------- Pending PCM queue (streaming decoders) ----------------
    void appendInterleavedToPending(const float* data, int nch, std::size_t frames) {
        if (!data || frames == 0 || nch <= 0) return;
        if (pcmPendingPos > 0) {
            if (pcmPendingPos >= pcmPending.size()) {
                pcmPending.clear();
                pcmPendingPos = 0;
            } else {
                pcmPending.erase(pcmPending.begin(), pcmPending.begin() + static_cast<std::ptrdiff_t>(pcmPendingPos));
                pcmPendingPos = 0;
            }
        }
        if (nch == 1) {
            pcmPending.reserve(pcmPending.size() + frames * 2);
            for (std::size_t i = 0; i < frames; ++i) {
                const float v = data[i];
                pcmPending.push_back(v);
                pcmPending.push_back(v);
            }
        } else if (nch == 2) {
            pcmPending.insert(pcmPending.end(), data, data + frames * 2);
        } else {
            pcmPending.reserve(pcmPending.size() + frames * 2);
            for (std::size_t i = 0; i < frames; ++i) {
                const float* f = data + i * static_cast<std::size_t>(nch);
                pcmPending.push_back(f[0]);
                pcmPending.push_back(f[1]);
            }
        }
    }

    std::size_t drainPendingPcm(float* out, std::size_t frames) {
        const std::size_t availFrames = (pcmPending.size() - pcmPendingPos) / 2;
        const std::size_t take = std::min(frames, availFrames);
        if (take == 0) return 0;
        std::memcpy(out, pcmPending.data() + pcmPendingPos, take * 2 * sizeof(float));
        pcmPendingPos += take * 2;
        if (pcmPendingPos >= pcmPending.size()) {
            pcmPending.clear();
            pcmPendingPos = 0;
        }
        return take;
    }

    bool decodeNextUnit() {
        switch (kind) {
            case CodecKind::Aac: return decodeNextAdtsAac();
            case CodecKind::M4aAac:
            case CodecKind::M4aAlac: return decodeNextMp4();
            case CodecKind::Opus: return decodeNextOggOpus();
            case CodecKind::Aiff: return decodeNextAiff();
            default: return false;
        }
    }

    std::size_t decodeNewFormat(float* outStereo, std::size_t frames) {
        std::size_t got = drainPendingPcm(outStereo, frames);
        int guard = 0;
        while (got < frames && guard++ < 4096) {
            if (stream.aborted()) break;
            const bool progressed = decodeNextUnit();
            if (!progressed) break;
            got += drainPendingPcm(outStereo + got * 2, frames - got);
        }
        decodedSrcFrames += got;
        return got;
    }

    std::size_t decodeRawStereo(float* outStereo, std::size_t frames) {
        if (stream.aborted()) return 0;
        if (isStreamingCodec(kind)) {
            return decodeNewFormat(outStereo, frames);
        }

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
    markErrorWithKind(errMsg, bgClassifyErrorText(errMsg));
}

void BgAudioEngine::markErrorWithKind(const std::string& errMsg, BgErrorKind kind) {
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
    // ONLY genuine transport failures are reported as NetError ("网络异常 · 按 A 重试").
    // Codec/copyright/auth failures use StreamError so the UI shows the real reason.
    const bool isNet = (kind == BgErrorKind::Network || kind == BgErrorKind::UrlExpired ||
                        kind == BgErrorKind::Unknown);
    errorKind_.store(kind, std::memory_order_release);
    netState_.store(isNet ? BgNetState::NetError : BgNetState::StreamError, std::memory_order_release);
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
                    // Classify the failure: only genuine transport failures are "网络异常";
                    // unsupported codecs / decode failures must NOT look like network problems!
                    BgErrorKind kind = BgErrorKind::Unknown;
                    const bool isHttpUrl = (openInfo.url.rfind("http://", 0) == 0 || openInfo.url.rfind("https://", 0) == 0);
                    if (urlExpired) {
                        kind = BgErrorKind::UrlExpired;
                    } else if (err.find("不支持") != std::string::npos || err.find("格式") != std::string::npos) {
                        kind = BgErrorKind::UnsupportedCodec;
                    } else if (err.find("解码") != std::string::npos) {
                        kind = BgErrorKind::DecodeFailed;
                    } else if (err.find("超时") != std::string::npos || err.find("连接") != std::string::npos ||
                               err.find("断点") != std::string::npos) {
                        kind = BgErrorKind::Network;
                    } else if (!isHttpUrl) {
                        kind = BgErrorKind::NotFound;
                    } else {
                        kind = BgErrorKind::Network;
                    }
                    errorKind_.store(kind, std::memory_order_release);
                    const bool isNet = (kind == BgErrorKind::Network || kind == BgErrorKind::UrlExpired);
                    netState_.store(isNet ? BgNetState::NetError : BgNetState::StreamError, std::memory_order_release);
                    netSpeedKBps_.store(0, std::memory_order_release);
                    state_.store(BgPlayState::Error, std::memory_order_release);
                    // Only auto-recover network/URL-expiry failures; a decoder/format failure is deterministic,
                    // auto-retrying it would just loop and produce "网络异常" forever.
                    if (isHttpUrl && isNet) {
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
            // Only a real transport failure (socket error / expired URL) triggers reconnect.
            // A clean EOF from the HTTP body is the real end of the audio — even if the track
            // metadata claims a longer duration (60s VIP preview clips, VBR drift, truncated
            // CDN files). Treating that as "premature network end" used to loop NetError forever!
            const bool transportFailed = wasHttp && (hadIoErr || urlExp);
            decoder->close();
            if (!interrupted && !quitting_.load(std::memory_order_acquire)) {
                if (transportFailed) {
                    char dbg[160];
                    std::snprintf(dbg, sizeof(dbg), "pos=%.1f/%.1f io=%d exp=%d eof=%d",
                                  curPos, totalDur, hadIoErr ? 1 : 0, urlExp ? 1 : 0, trueEof ? 1 : 0);
                    logAudioDiag("recover", dbg);
                    {
                        std::lock_guard<std::mutex> el(errMutex_);
                        lastError_ = urlExp ? "音频直链已过期，正在刷新" : "网络连接中断，尝试断点续播";
                    }
                    errorKind_.store(urlExp ? BgErrorKind::UrlExpired : BgErrorKind::Network, std::memory_order_release);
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
