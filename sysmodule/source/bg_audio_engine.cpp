#include "folia/sys/bg_audio_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#if defined(__SWITCH__)
#include <malloc.h>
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

constexpr std::size_t kAudOutFrames = 2048; // ~42.7 ms at 48 kHz
constexpr std::size_t kAudOutBytes  = kAudOutFrames * 2 * sizeof(std::int16_t); // 8192 bytes (exact 0x1000 multiple)
constexpr std::size_t kHttpChunkBytes = 96 * 1024; // 96 KiB Range fetch blocks

// Unified local-file + HTTP/HTTPS Range seekable stream for dr_mp3 / dr_flac / dr_wav.
class BgByteStream {
public:
    bool open(
        const StreamInfo& stream,
        const std::shared_ptr<IHttpClient>& http,
        std::atomic<std::uint64_t>* genPtr,
        std::uint64_t myGen,
        std::atomic<bool>* quittingPtr) {
        close();
        stream_ = stream;
        http_ = http;
        genPtr_ = genPtr;
        myGen_ = myGen;
        quittingPtr_ = quittingPtr;
        pos_ = 0;
        totalSize_ = -1;
        bufStart_ = 0;
        buf_.clear();

        isHttp_ = (stream.url.rfind("http://", 0) == 0 || stream.url.rfind("https://", 0) == 0);
        if (!isHttp_) {
            file_ = std::fopen(stream.url.c_str(), "rb");
            if (!file_) return false;
            std::fseek(file_, 0, SEEK_END);
            long sz = std::ftell(file_);
            std::fseek(file_, 0, SEEK_SET);
            totalSize_ = (sz > 0) ? static_cast<std::int64_t>(sz) : -1;
            return true;
        }

        if (!http_) return false;
        return fetchBlockAt(0);
    }

    void close() {
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
        buf_.clear();
        buf_.shrink_to_fit();
        pos_ = 0;
        totalSize_ = -1;
        bufStart_ = 0;
    }

    ~BgByteStream() { close(); }

    bool aborted() const {
        if (quittingPtr_ && quittingPtr_->load(std::memory_order_acquire)) return true;
        if (genPtr_ && genPtr_->load(std::memory_order_acquire) != myGen_) return true;
        return false;
    }

    std::size_t read(void* dst, std::size_t bytes) {
        if (!dst || bytes == 0 || aborted()) return 0;
        if (!isHttp_) {
            if (!file_) return 0;
            std::size_t got = std::fread(dst, 1, bytes, file_);
            pos_ += static_cast<std::int64_t>(got);
            return got;
        }

        auto* out = static_cast<std::uint8_t*>(dst);
        std::size_t totalRead = 0;
        while (totalRead < bytes && !aborted()) {
            if (totalSize_ >= 0 && pos_ >= totalSize_) break;

            if (pos_ < bufStart_ || pos_ >= bufStart_ + static_cast<std::int64_t>(buf_.size())) {
                if (!fetchBlockAt(pos_)) break;
                if (buf_.empty()) break;
            }
            const std::size_t off = static_cast<std::size_t>(pos_ - bufStart_);
            const std::size_t avail = buf_.size() - off;
            const std::size_t n = std::min(bytes - totalRead, avail);
            std::memcpy(out + totalRead, buf_.data() + off, n);
            pos_ += static_cast<std::int64_t>(n);
            totalRead += n;
        }
        return totalRead;
    }

    bool seek(std::int64_t offset, int origin) {
        if (aborted()) return false;
        std::int64_t next = pos_;
        if (origin == SEEK_SET) next = offset;
        else if (origin == SEEK_CUR) next = pos_ + offset;
        else if (origin == SEEK_END) {
            if (totalSize_ < 0) return false;
            next = totalSize_ + offset;
        } else {
            return false;
        }
        if (next < 0) next = 0;
        if (totalSize_ >= 0 && next > totalSize_) next = totalSize_;

        if (!isHttp_) {
            if (!file_) return false;
            if (std::fseek(file_, static_cast<long>(next), SEEK_SET) != 0) return false;
            pos_ = next;
            return true;
        }
        pos_ = next;
        return true;
    }

    std::int64_t tell() const { return pos_; }
    std::int64_t totalSize() const { return totalSize_; }
    bool isHttp() const { return isHttp_; }
    const std::string& url() const { return stream_.url; }

    // Peek up to `maxBytes` at offset 0 and reset position to 0.
    std::size_t peekHeader(std::uint8_t* dst, std::size_t maxBytes) {
        if (!seek(0, SEEK_SET)) return 0;
        std::size_t n = read(dst, maxBytes);
        seek(0, SEEK_SET);
        return n;
    }

private:
    bool fetchBlockAt(std::int64_t offset) {
        if (!http_ || aborted()) return false;
        if (totalSize_ >= 0 && offset >= totalSize_) {
            buf_.clear();
            bufStart_ = offset;
            return false;
        }

        // Retry once on transient network / sleep-wake socket drop
        for (int attempt = 0; attempt < 2 && !aborted(); ++attempt) {
            HttpRequest req;
            req.method = "GET";
            req.url = stream_.url;
            req.timeoutMs = 12000;
            const std::int64_t endByte = (totalSize_ > 0)
                ? std::min<std::int64_t>(totalSize_ - 1, offset + static_cast<std::int64_t>(kHttpChunkBytes) - 1)
                : (offset + static_cast<std::int64_t>(kHttpChunkBytes) - 1);
            req.headers["Range"] = "bytes=" + std::to_string(offset) + "-" + std::to_string(endByte);
            for (const auto& h : stream_.headers) {
                req.headers[h.first] = h.second;
            }

            std::vector<std::uint8_t> tmp;
            tmp.reserve(kHttpChunkBytes);
            auto resp = http_->streamGet(req, [&](const std::uint8_t* data, std::size_t sz) -> bool {
                if (aborted()) return false;
                if (tmp.size() + sz > kHttpChunkBytes * 2) {
                    const std::size_t rem = (kHttpChunkBytes * 2 > tmp.size()) ? (kHttpChunkBytes * 2 - tmp.size()) : 0;
                    if (rem > 0) tmp.insert(tmp.end(), data, data + rem);
                    return false;
                }
                tmp.insert(tmp.end(), data, data + sz);
                return true;
            });

            if (aborted()) return false;

            if ((resp.statusCode == 206 || resp.statusCode == 200) && !tmp.empty()) {
                auto crIt = resp.headers.find("content-range");
                if (crIt != resp.headers.end()) {
                    const std::size_t slash = crIt->second.rfind('/');
                    if (slash != std::string::npos) {
                        std::int64_t sz = std::strtoll(crIt->second.c_str() + slash + 1, nullptr, 10);
                        if (sz > 0) totalSize_ = sz;
                    }
                } else if (resp.statusCode == 200) {
                    auto clIt = resp.headers.find("content-length");
                    if (clIt != resp.headers.end()) {
                        std::int64_t sz = std::strtoll(clIt->second.c_str(), nullptr, 10);
                        if (sz > 0) totalSize_ = sz;
                    }
                    if (offset > 0) {
                        // Server ignored Range header; cannot satisfy non-zero offset cleanly
                        return false;
                    }
                }
                buf_ = std::move(tmp);
                bufStart_ = offset;
                return true;
            }

            // Brief pause before single retry (handles Switch wake-from-sleep Wi-Fi reconnect)
            if (attempt == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(350));
            }
        }
        return false;
    }

    StreamInfo stream_;
    std::shared_ptr<IHttpClient> http_;
    std::atomic<std::uint64_t>* genPtr_ = nullptr;
    std::uint64_t myGen_ = 0;
    std::atomic<bool>* quittingPtr_ = nullptr;

    bool isHttp_ = false;
    std::FILE* file_ = nullptr;
    std::int64_t pos_ = 0;
    std::int64_t totalSize_ = -1;
    std::int64_t bufStart_ = 0;
    std::vector<std::uint8_t> buf_;
};

// --- dr_libs stream bridge callbacks ---
std::size_t mp3OnRead(void* pUserData, void* pBufferOut, std::size_t bytesToRead) {
    return static_cast<BgByteStream*>(pUserData)->read(pBufferOut, bytesToRead);
}
drmp3_bool32 mp3OnSeek(void* pUserData, int offset, drmp3_seek_origin origin) {
    int whence = (origin == DRMP3_SEEK_SET) ? SEEK_SET
        : (origin == DRMP3_SEEK_CUR ? SEEK_CUR : SEEK_END);
    return static_cast<BgByteStream*>(pUserData)->seek(offset, whence) ? DRMP3_TRUE : DRMP3_FALSE;
}
drmp3_bool32 mp3OnTell(void* pUserData, drmp3_int64* pCursor) {
    if (!pCursor) return DRMP3_FALSE;
    *pCursor = static_cast<BgByteStream*>(pUserData)->tell();
    return DRMP3_TRUE;
}

std::size_t flacOnRead(void* pUserData, void* pBufferOut, std::size_t bytesToRead) {
    return static_cast<BgByteStream*>(pUserData)->read(pBufferOut, bytesToRead);
}
drflac_bool32 flacOnSeek(void* pUserData, int offset, drflac_seek_origin origin) {
    int whence = (origin == DRFLAC_SEEK_SET) ? SEEK_SET
        : (origin == DRFLAC_SEEK_CUR ? SEEK_CUR : SEEK_END);
    return static_cast<BgByteStream*>(pUserData)->seek(offset, whence) ? DRFLAC_TRUE : DRFLAC_FALSE;
}
drflac_bool32 flacOnTell(void* pUserData, drflac_int64* pCursor) {
    if (!pCursor) return DRFLAC_FALSE;
    *pCursor = static_cast<BgByteStream*>(pUserData)->tell();
    return DRFLAC_TRUE;
}

std::size_t wavOnRead(void* pUserData, void* pBufferOut, std::size_t bytesToRead) {
    return static_cast<BgByteStream*>(pUserData)->read(pBufferOut, bytesToRead);
}
drwav_bool32 wavOnSeek(void* pUserData, int offset, drwav_seek_origin origin) {
    int whence = (origin == DRWAV_SEEK_SET) ? SEEK_SET
        : (origin == DRWAV_SEEK_CUR ? SEEK_CUR : SEEK_END);
    return static_cast<BgByteStream*>(pUserData)->seek(offset, whence) ? DRWAV_TRUE : DRWAV_FALSE;
}
drwav_bool32 wavOnTell(void* pUserData, drwav_int64* pCursor) {
    if (!pCursor) return DRWAV_FALSE;
    *pCursor = static_cast<BgByteStream*>(pUserData)->tell();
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
    BgByteStream stream;
    drmp3 mp3{};
    drflac* flac = nullptr;
    drwav wav{};
    stb_vorbis* vorbis = nullptr;
    std::vector<std::uint8_t> vorbisMemBuf;

    int sampleRate = 48000;
    int channels = 2;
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
        double fallbackDurSec,
        const std::shared_ptr<IHttpClient>& http,
        std::atomic<std::uint64_t>* genPtr,
        std::uint64_t myGen,
        std::atomic<bool>* quittingPtr,
        std::string& errOut) {
        close();
        if (!stream.open(info, http, genPtr, myGen, quittingPtr)) {
            errOut = stream.isHttp() ? "在线音频流连接失败" : "无法打开本地音频文件";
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
            } else if (stream.totalSize() > 0 && stream.totalSize() <= 12 * 1024 * 1024) {
                vorbisMemBuf.resize(static_cast<std::size_t>(stream.totalSize()));
                std::size_t got = stream.read(vorbisMemBuf.data(), vorbisMemBuf.size());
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
        stream.seek(0, SEEK_SET);
        if (drmp3_init(&mp3, &mp3OnRead, &mp3OnSeek, &mp3OnTell, nullptr, &stream, nullptr) &&
            mp3.sampleRate > 0 && mp3.channels > 0) {
            kind = CodecKind::Mp3;
            sampleRate = static_cast<int>(mp3.sampleRate);
            channels = static_cast<int>(mp3.channels);
            // Avoid full-stream scan for remote HTTP MP3s (fast startup!); estimate frames from duration/bitrate
            if (!stream.isHttp()) {
                totalSrcFrames = drmp3_get_pcm_frame_count(&mp3);
            } else if (fallbackDurSec > 0.5) {
                totalSrcFrames = static_cast<std::uint64_t>(fallbackDurSec * sampleRate);
            } else if (stream.totalSize() > 0 && info.bitrateKbps > 0) {
                const double estSec = (static_cast<double>(stream.totalSize()) * 8.0) / (static_cast<double>(info.bitrateKbps) * 1000.0);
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
        const std::uint64_t targetFrame = static_cast<std::uint64_t>(targetSec * static_cast<double>(sampleRate));
        bool ok = false;
        if (kind == CodecKind::Mp3) {
            ok = (drmp3_seek_to_pcm_frame(&mp3, targetFrame) == DRMP3_TRUE);
        } else if (kind == CodecKind::Flac && flac) {
            ok = (drflac_seek_to_pcm_frame(flac, targetFrame) == DRFLAC_TRUE);
        } else if (kind == CodecKind::Wav) {
            ok = (drwav_seek_to_pcm_frame(&wav, targetFrame) == DRWAV_TRUE);
        } else if (kind == CodecKind::Ogg && vorbis) {
            ok = (stb_vorbis_seek(vorbis, static_cast<unsigned int>(targetFrame)) != 0);
        }
        if (ok) {
            decodedSrcFrames = targetFrame;
            srcChunkFrames = 0;
            srcCursor = 0.0;
        }
        return ok;
    }

    // Reads `outFrames` stereo float frames at 48000 Hz into `outStereo` (size >= outFrames * 2).
    // Returns number of output frames written (< outFrames indicates EOF or abort).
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
                constexpr std::size_t kRefillFrames = 1024;
                srcChunk.resize(kRefillFrames * 2);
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

        // Decode into temporary buffer if channel count != 2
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

BgAudioEngine::BgAudioEngine(std::shared_ptr<IHttpClient> http)
    : http_(std::move(http)) {}

BgAudioEngine::~BgAudioEngine() {
    shutdown();
}

#if defined(__SWITCH__)
void* BgAudioEngine::playbackThreadEntry(void* arg) {
    static_cast<BgAudioEngine*>(arg)->playbackThreadMain();
    return nullptr;
}
#endif

bool BgAudioEngine::init() {
    if (initialized_.exchange(true)) return true;
    quitting_.store(false, std::memory_order_release);
#if defined(__SWITCH__)
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 128 * 1024); // Lean 128 KiB thread stack for sysmodule RAM budget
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

void BgAudioEngine::playStream(const StreamInfo& stream, double knownDurationSec) {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(cmdMutex_);
        pendingStream_ = stream;
        pendingDuration_ = knownDurationSec;
        hasPendingOpen_ = true;
        hasPendingStop_ = false;
        hasPendingSeek_ = false;
    }
    paused_.store(false, std::memory_order_release);
    positionSec_.store(0.0, std::memory_order_release);
    if (knownDurationSec > 0.0) {
        durationSec_.store(knownDurationSec, std::memory_order_release);
    }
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
    state_.store(BgPlayState::Idle, std::memory_order_release);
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
    cmdCv_.notify_all();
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

void BgAudioEngine::syncGameVolumeIfNeeded(bool force) {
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
    void* pcmPool[2] = {nullptr, nullptr};
    AudioOutBuffer outBufs[2]{};
    int nextBufIdx = 0;
    int queuedCount = 0;

    auto ensureAudOut = [&]() -> bool {
        if (audReady) return true;
        if (R_FAILED(audoutInitialize())) return false;
        if (R_FAILED(audoutStartAudioOut())) {
            audoutExit();
            return false;
        }
        for (int i = 0; i < 2; ++i) {
            pcmPool[i] = memalign(0x1000, kAudOutBytes);
            if (!pcmPool[i]) return false;
            std::memset(pcmPool[i], 0, kAudOutBytes);
            outBufs[i].next = nullptr;
            outBufs[i].buffer = pcmPool[i];
            outBufs[i].buffer_size = kAudOutBytes;
            outBufs[i].data_size = kAudOutBytes;
            outBufs[i].data_offset = 0;
        }
        audReady = true;
        return true;
    };

    auto flushAudOut = [&]() {
        if (!audReady) return;
        while (queuedCount > 0) {
            AudioOutBuffer* released = nullptr;
            u32 count = 0;
            if (R_FAILED(audoutWaitPlayFinish(&released, &count, 200000000ULL)) || count == 0) {
                break;
            }
            queuedCount = std::max(0, queuedCount - static_cast<int>(count));
        }
        queuedCount = 0;
    };
#endif

    ActiveDecoder decoder;
    std::vector<float> mixFloat(kAudOutFrames * 2, 0.0f);
    float smoothGain = musicVolume_.load(std::memory_order_acquire);
    float lpBass = 0.0f;
    float lpMid = 0.0f;
    auto lastGamePoll = std::chrono::steady_clock::now();

    while (!quitting_.load(std::memory_order_acquire)) {
        // Periodically apply saved game volume whenever a new Switch game launches
        const auto now = std::chrono::steady_clock::now();
        const bool pollGame = (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastGamePoll).count() >= 1500);
        if (pollGame) lastGamePoll = now;
        syncGameVolumeIfNeeded(pollGame);

        bool doOpen = false, doStop = false, doSeek = false;
        StreamInfo openInfo;
        double openDur = 0.0;
        double seekTarget = 0.0;

        {
            std::unique_lock<std::mutex> lock(cmdMutex_);
            if (!hasPendingOpen_ && !hasPendingStop_ && !hasPendingSeek_ &&
                (decoder.kind == CodecKind::None || paused_.load(std::memory_order_acquire))) {
                cmdCv_.wait_for(lock, std::chrono::milliseconds(120));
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
                hasPendingOpen_ = false;
            }
            if (hasPendingSeek_) {
                doSeek = true;
                seekTarget = pendingSeekSec_;
                hasPendingSeek_ = false;
            }
        }

        if (doStop) {
            decoder.close();
#if defined(__SWITCH__)
            flushAudOut();
#endif
            {
                std::lock_guard<std::mutex> bl(bandsMutex_);
                bands_ = AudioBands{};
            }
            state_.store(BgPlayState::Idle, std::memory_order_release);
            continue;
        }

        if (doOpen) {
            const std::uint64_t myGen = generation_.load(std::memory_order_acquire);
            std::string err;
            if (decoder.open(openInfo, openDur, http_, &generation_, myGen, &quitting_, err)) {
                durationSec_.store(decoder.durationSec(openDur), std::memory_order_release);
                positionSec_.store(0.0, std::memory_order_release);
                state_.store(paused_.load(std::memory_order_acquire) ? BgPlayState::Paused : BgPlayState::Playing,
                             std::memory_order_release);
            } else {
                if (generation_.load(std::memory_order_acquire) == myGen && !quitting_.load(std::memory_order_acquire)) {
                    {
                        std::lock_guard<std::mutex> el(errMutex_);
                        lastError_ = err;
                    }
                    state_.store(BgPlayState::Error, std::memory_order_release);
                }
            }
            continue;
        }

        if (doSeek && decoder.kind != CodecKind::None) {
            if (decoder.seekToSec(seekTarget)) {
                positionSec_.store(decoder.positionSec(), std::memory_order_release);
            }
        }

        if (decoder.kind == CodecKind::None || paused_.load(std::memory_order_acquire)) {
            {
                std::lock_guard<std::mutex> bl(bandsMutex_);
                bands_.bass *= 0.85f;
                bands_.mid *= 0.85f;
                bands_.treble *= 0.85f;
                bands_.peakPower *= 0.85f;
            }
            continue;
        }

        // Decode next 2048 stereo 48kHz frames (~42.7ms)
        const std::size_t got = decoder.readStereo48k(mixFloat.data(), kAudOutFrames);
        if (got == 0) {
            const bool interrupted = decoder.stream.aborted();
            decoder.close();
            if (!interrupted && !quitting_.load(std::memory_order_acquire)) {
                state_.store(BgPlayState::Idle, std::memory_order_release);
                std::function<void()> cb;
                {
                    std::lock_guard<std::mutex> cl(cbMutex_);
                    cb = onTrackEnded_;
                }
                if (cb) cb();
            }
            continue;
        }

        if (got < kAudOutFrames) {
            std::memset(mixFloat.data() + got * 2, 0, (kAudOutFrames - got) * 2 * sizeof(float));
        }

        // Smooth pop-free volume scaling + lightweight 3-band energy meter for Foreground Lyric Stage sync
        const float targetGain = musicVolume_.load(std::memory_order_acquire);
        float sumRms = 0.0f, sumBass = 0.0f, sumMid = 0.0f, sumHigh = 0.0f;

#if defined(__SWITCH__)
        if (!ensureAudOut()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        // Wait for a free audout slot if 2 buffers are already in flight
        if (queuedCount >= 2) {
            AudioOutBuffer* released = nullptr;
            u32 count = 0;
            if (R_SUCCEEDED(audoutWaitPlayFinish(&released, &count, UINT64_MAX)) && count > 0) {
                queuedCount = std::max(0, queuedCount - static_cast<int>(count));
            }
        }
        auto* dst = static_cast<std::int16_t*>(pcmPool[nextBufIdx]);
#else
        std::vector<std::int16_t> dummyDst(kAudOutFrames * 2);
        std::int16_t* dst = dummyDst.data();
#endif

        for (std::size_t i = 0; i < kAudOutFrames; ++i) {
            smoothGain += (targetGain - smoothGain) * 0.0025f;
            const float l = mixFloat[i * 2 + 0];
            const float r = mixFloat[i * 2 + 1];
            const float mono = 0.5f * (l + r);

            lpBass += (mono - lpBass) * 0.032f;
            lpMid  += (mono - lpMid) * 0.24f;
            const float midBand = lpMid - lpBass;
            const float highBand = mono - lpMid;
            sumBass += lpBass * lpBass;
            sumMid  += midBand * midBand;
            sumHigh += highBand * highBand;
            sumRms  += mono * mono;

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
        }

        positionSec_.store(decoder.positionSec(), std::memory_order_release);

#if defined(__SWITCH__)
        outBufs[nextBufIdx].data_size = kAudOutBytes;
        if (R_SUCCEEDED(audoutAppendAudioOutBuffer(&outBufs[nextBufIdx]))) {
            ++queuedCount;
            nextBufIdx = (nextBufIdx + 1) & 1;
        }
#else
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
#endif
    }

    decoder.close();
#if defined(__SWITCH__)
    if (audReady) {
        flushAudOut();
        audoutStopAudioOut();
        audoutExit();
        for (int i = 0; i < 2; ++i) {
            if (pcmPool[i]) {
                std::free(pcmPool[i]);
                pcmPool[i] = nullptr;
            }
        }
    }
#endif
}

} // namespace folia::sys
