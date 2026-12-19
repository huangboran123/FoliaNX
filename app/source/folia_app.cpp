#include "folia/app/folia_app.hpp"
#include "folia/app/qr_texture.hpp"
#include "folia/crypto_vault.hpp"
#include "folia/json_safe.hpp"

// Borealis's bundled NanoVG already links the stb_image implementation.
#include <stb_image.h>

#if defined(FOLIANX_HAS_FFMPEG)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/pixfmt.h>
}
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace folia::app {
namespace {

constexpr const char* kVaultPath = "sdmc:/switch/FoliaNX/vault.fnx";
constexpr const char* kVaultLocalKey = "FoliaNX-Switch-Local-Session-Key-v1";
constexpr std::size_t kMaxCoverCacheEntries = 64;
constexpr int kMaxThumbDim = 256;

constexpr std::size_t kBgQueueWindowMax = 200;
constexpr std::size_t kBgQueueJsonCap   = 460 * 1024;

bool isSameTrack(const Track& a, const Track& b) {
    if (a.source != b.source) return false;
    if (a.source == SourceId::Local && !a.localPath.empty() && !b.localPath.empty()) {
        return a.localPath == b.localPath;
    }
    if (!a.id.empty() && !b.id.empty()) {
        return a.id == b.id;
    }
    return !a.title.empty() && a.title == b.title && a.artist == b.artist;
}

struct BgQueueSlice {
    std::vector<Track> tracks;
    std::string json;
    int mappedIndex = 0;
};

// Build a <=200-track sliding window centered around `startIndex` so large 300+ song playlists
// NEVER lose or shift the user's selected track index between FoliaNX.nro and folia-sys!
BgQueueSlice buildBgQueueSlice(const std::vector<Track>& allTracks, int startIndex) {
    BgQueueSlice out;
    if (allTracks.empty()) return out;

    const int total = static_cast<int>(allTracks.size());
    const int clampedStart = std::clamp(startIndex, 0, total - 1);
    int winStart = 0;
    int winEnd = total;
    if (total > static_cast<int>(kBgQueueWindowMax)) {
        winStart = std::max(0, std::min(clampedStart - 50, total - static_cast<int>(kBgQueueWindowMax)));
        winEnd = winStart + static_cast<int>(kBgQueueWindowMax);
    }

    // Serialize while staying strictly below the 512 KiB IPC buffer limit; always keep the selected track!
    nlohmann::json arr = nlohmann::json::array();
    std::size_t approxBytes = 2;
    int newStart = clampedStart - winStart;
    out.tracks.reserve(static_cast<std::size_t>(winEnd - winStart));

    for (int i = winStart; i < winEnd; ++i) {
        const Track& t = allTracks[static_cast<std::size_t>(i)];
        nlohmann::json item{
            {"source", static_cast<int>(t.source)},
            {"id", t.id},
            {"title", t.title},
            {"artist", t.artist},
            {"album", t.album},
            {"coverUrl", t.coverUrl},
            {"localPath", t.localPath},
            {"extraMid", t.extraMid},
            {"mediaMid", t.mediaMid},
            {"durationSec", t.durationSec},
            {"playable", t.playable},
            {"isVip", t.isVip},
        };
        const std::size_t est = item.dump().size() + 1;
        if (!out.tracks.empty() && approxBytes + est > kBgQueueJsonCap) {
            if (i <= clampedStart) {
                // Selected track didn't fit yet — fall back to a compact slice starting right at clampedStart!
                out.tracks.clear();
                arr = nlohmann::json::array();
                approxBytes = 2;
                newStart = 0;
                for (int j = clampedStart; j < winEnd; ++j) {
                    const Track& tj = allTracks[static_cast<std::size_t>(j)];
                    nlohmann::json ij{
                        {"source", static_cast<int>(tj.source)},
                        {"id", tj.id},
                        {"title", tj.title},
                        {"artist", tj.artist},
                        {"album", tj.album},
                        {"coverUrl", tj.coverUrl},
                        {"localPath", tj.localPath},
                        {"extraMid", tj.extraMid},
                        {"mediaMid", tj.mediaMid},
                        {"durationSec", tj.durationSec},
                        {"playable", tj.playable},
                        {"isVip", tj.isVip},
                    };
                    const std::size_t estJ = ij.dump().size() + 1;
                    if (!out.tracks.empty() && approxBytes + estJ > kBgQueueJsonCap) break;
                    approxBytes += estJ;
                    out.tracks.push_back(tj);
                    arr.push_back(std::move(ij));
                }
            }
            break;
        }
        approxBytes += est;
        out.tracks.push_back(t);
        arr.push_back(std::move(item));
    }

    out.mappedIndex = out.tracks.empty() ? 0 : std::clamp(newStart, 0, static_cast<int>(out.tracks.size()) - 1);
    out.json = arr.dump();
    return out;
}

std::vector<Track> deserializeQueueFromBg(const std::string& jsonUtf8) {
    std::vector<Track> out;
    auto j = nlohmann::json::parse(jsonUtf8, nullptr, false);
    if (!j.is_array()) return out;
    out.reserve(j.size());
    for (const auto& item : j) {
        Track t;
        t.source = static_cast<SourceId>(std::clamp(jsonInt(item, "source", 0), 0, 3));
        t.id = jsonStr(item, "id");
        t.title = jsonStr(item, "title");
        t.artist = jsonStr(item, "artist");
        t.album = jsonStr(item, "album");
        t.coverUrl = jsonStr(item, "coverUrl");
        t.localPath = jsonStr(item, "localPath");
        t.extraMid = jsonStr(item, "extraMid");
        t.mediaMid = jsonStr(item, "mediaMid");
        t.durationSec = jsonDouble(item, "durationSec", 0.0);
        t.playable = jsonBool(item, "playable", true);
        t.isVip = jsonBool(item, "isVip", false);
        if (!t.id.empty() || !t.localPath.empty()) {
            out.push_back(std::move(t));
        }
    }
    return out;
}

// Fast bilinear-ish box downscale to keep Switch GPU texture memory tiny & crisp
void downscaleRgbaToMaxDim(const unsigned char* src, int w, int h, int maxDim, DecodedCoverPixels& out) {
    if (w <= maxDim && h <= maxDim) {
        out.width = w;
        out.height = h;
        out.rgba.assign(src, src + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
        return;
    }
    const float scale = static_cast<float>(maxDim) / static_cast<float>(std::max(w, h));
    const int dw = std::max(1, static_cast<int>(w * scale));
    const int dh = std::max(1, static_cast<int>(h * scale));
    out.width = dw;
    out.height = dh;
    out.rgba.resize(static_cast<std::size_t>(dw) * static_cast<std::size_t>(dh) * 4);

    for (int y = 0; y < dh; ++y) {
        int sy = std::min(h - 1, static_cast<int>((static_cast<float>(y) + 0.5f) / scale));
        for (int x = 0; x < dw; ++x) {
            int sx = std::min(w - 1, static_cast<int>((static_cast<float>(x) + 0.5f) / scale));
            const unsigned char* sp = src + (static_cast<std::size_t>(sy) * static_cast<std::size_t>(w) + static_cast<std::size_t>(sx)) * 4;
            std::uint8_t* dp = out.rgba.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(dw) + static_cast<std::size_t>(x)) * 4;
            dp[0] = sp[0];
            dp[1] = sp[1];
            dp[2] = sp[2];
            dp[3] = sp[3];
        }
    }
}

void downscaleRgbaIfNeeded(const unsigned char* src, int w, int h, DecodedCoverPixels& out) {
    downscaleRgbaToMaxDim(src, w, h, kMaxThumbDim, out);
}

bool decodeWallpaperToRgba(const std::uint8_t* data, std::size_t size, DecodedCoverPixels& out) {
    if (!data || size < 12) return false;
    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 4);
    if (pixels && w > 0 && h > 0) {
        downscaleRgbaToMaxDim(pixels, w, h, 640, out);
        stbi_image_free(pixels);
        return true;
    }
    if (pixels) stbi_image_free(pixels);
    return false;
}

bool decodeImageToRgba(const std::uint8_t* data, std::size_t size, DecodedCoverPixels& out) {
    if (!data || size < 12) return false;

    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 4);
    if (pixels && w > 0 && h > 0) {
        downscaleRgbaIfNeeded(pixels, w, h, out);
        stbi_image_free(pixels);
        return true;
    }
    if (pixels) stbi_image_free(pixels);

#if defined(FOLIANX_HAS_FFMPEG)
    // Fallback for WebP avatars/covers returned by QQ/WeChat/NetEase CDNs (RIFF....WEBP)
    if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) {
        const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_WEBP);
        if (!codec) return false;
        AVCodecContext* ctx = avcodec_alloc_context3(codec);
        if (!ctx) return false;
        bool ok = false;
        if (avcodec_open2(ctx, codec, nullptr) == 0) {
            AVPacket* pkt = av_packet_alloc();
            AVFrame* frame = av_frame_alloc();
            if (pkt && frame && av_new_packet(pkt, static_cast<int>(size)) == 0) {
                std::memcpy(pkt->data, data, size);
                if (avcodec_send_packet(ctx, pkt) == 0 && avcodec_receive_frame(ctx, frame) == 0 &&
                    frame->width > 0 && frame->height > 0) {
                    const int srcW = frame->width;
                    const int srcH = frame->height;
                    std::vector<std::uint8_t> rgbaBuf(static_cast<std::size_t>(srcW) * static_cast<std::size_t>(srcH) * 4, 255);
                    auto clampU8 = [](int v) -> std::uint8_t {
                        return static_cast<std::uint8_t>(std::clamp(v, 0, 255));
                    };
                    if (frame->format == AV_PIX_FMT_RGBA || frame->format == AV_PIX_FMT_BGRA) {
                        const bool isBgra = (frame->format == AV_PIX_FMT_BGRA);
                        for (int y = 0; y < srcH; ++y) {
                            const uint8_t* sp = frame->data[0] + y * frame->linesize[0];
                            uint8_t* dp = rgbaBuf.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(srcW) * 4;
                            for (int x = 0; x < srcW; ++x) {
                                dp[x * 4 + 0] = sp[x * 4 + (isBgra ? 2 : 0)];
                                dp[x * 4 + 1] = sp[x * 4 + 1];
                                dp[x * 4 + 2] = sp[x * 4 + (isBgra ? 0 : 2)];
                                dp[x * 4 + 3] = sp[x * 4 + 3];
                            }
                        }
                        downscaleRgbaIfNeeded(rgbaBuf.data(), srcW, srcH, out);
                        ok = true;
                    } else if (frame->format == AV_PIX_FMT_RGB24) {
                        for (int y = 0; y < srcH; ++y) {
                            const uint8_t* sp = frame->data[0] + y * frame->linesize[0];
                            uint8_t* dp = rgbaBuf.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(srcW) * 4;
                            for (int x = 0; x < srcW; ++x) {
                                dp[x * 4 + 0] = sp[x * 3 + 0];
                                dp[x * 4 + 1] = sp[x * 3 + 1];
                                dp[x * 4 + 2] = sp[x * 3 + 2];
                                dp[x * 4 + 3] = 255;
                            }
                        }
                        downscaleRgbaIfNeeded(rgbaBuf.data(), srcW, srcH, out);
                        ok = true;
                    } else if (frame->format == AV_PIX_FMT_YUV420P || frame->format == AV_PIX_FMT_YUVA420P ||
                               frame->format == AV_PIX_FMT_YUVJ420P) {
                        const bool hasAlpha = (frame->format == AV_PIX_FMT_YUVA420P && frame->data[3] != nullptr);
                        for (int y = 0; y < srcH; ++y) {
                            const uint8_t* yRow = frame->data[0] + y * frame->linesize[0];
                            const uint8_t* uRow = frame->data[1] + (y / 2) * frame->linesize[1];
                            const uint8_t* vRow = frame->data[2] + (y / 2) * frame->linesize[2];
                            const uint8_t* aRow = hasAlpha ? (frame->data[3] + y * frame->linesize[3]) : nullptr;
                            uint8_t* dp = rgbaBuf.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(srcW) * 4;
                            for (int x = 0; x < srcW; ++x) {
                                const int Y = yRow[x];
                                const int U = uRow[x / 2] - 128;
                                const int V = vRow[x / 2] - 128;
                                dp[x * 4 + 0] = clampU8(Y + ((359 * V) >> 8));
                                dp[x * 4 + 1] = clampU8(Y - ((88 * U + 183 * V) >> 8));
                                dp[x * 4 + 2] = clampU8(Y + ((454 * U) >> 8));
                                dp[x * 4 + 3] = aRow ? aRow[x] : 255;
                            }
                        }
                        downscaleRgbaIfNeeded(rgbaBuf.data(), srcW, srcH, out);
                        ok = true;
                    }
                }
            }
            if (frame) av_frame_free(&frame);
            if (pkt) av_packet_free(&pkt);
        }
        avcodec_free_context(&ctx);
        return ok;
    }
#endif
    return false;
}

} // namespace

#if defined(__SWITCH__)
void* BackgroundWorker::entry(void* arg) {
    static_cast<BackgroundWorker*>(arg)->loop();
    return nullptr;
}
#endif

void BackgroundWorker::start(std::size_t stackBytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) return;
    stopping_ = false;
#if defined(__SWITCH__)
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stackBytes);
    started_ = (pthread_create(&thread_, &attr, &BackgroundWorker::entry, this) == 0);
    pthread_attr_destroy(&attr);
#else
    (void)stackBytes;
    thread_ = std::thread(&BackgroundWorker::loop, this);
    started_ = true;
#endif
}

void BackgroundWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_) return;
        stopping_ = true;
        queue_.clear();
    }
    cv_.notify_all();
#if defined(__SWITCH__)
    pthread_join(thread_, nullptr);
#else
    if (thread_.joinable()) thread_.join();
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = false;
}

void BackgroundWorker::post(std::function<void()> task, bool clearPending) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_ || stopping_) return;
        if (clearPending) queue_.clear();
        queue_.push_back(std::move(task));
    }
    cv_.notify_one();
}

void BackgroundWorker::loop() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
            if (stopping_ && queue_.empty()) break;
            task = std::move(queue_.front());
            queue_.pop_front();
        }
        if (task) {
            try {
                task();
            } catch (...) {
            }
        }
    }
}

FoliaAppController::FoliaAppController()
#if defined(FOLIANX_HAS_CURL)
    : http_(createCurlHttpClient())
#else
    : http_(nullptr)
#endif
    , amll_(std::make_shared<AmllLyricProvider>(http_))
    , localSource_(std::make_shared<LocalMusicSource>("sdmc:/music"))
    , neteaseSource_(std::make_shared<NeteaseDirectSource>(http_))
    , qqSource_(std::make_shared<QqDirectSource>(http_))
    , navidromeSource_(std::make_shared<NavidromeDirectSource>(http_))
    , registry_(amll_)
    , audio_(http_) {
    registry_.registerSource(localSource_);
    registry_.registerSource(neteaseSource_);
    registry_.registerSource(qqSource_);
    registry_.registerSource(navidromeSource_);

    currentPalette_ = ColorExtractor::defaultPalette(false);
    targetPalette_ = currentPalette_;
}

FoliaAppController::~FoliaAppController() {
    shutdown();
}

bool FoliaAppController::initialize() {
    std::error_code ec;
    std::filesystem::create_directories("sdmc:/switch/FoliaNX", ec);
    ioWorker_.start(512 * 1024);
    playWorker_.start(512 * 1024);
    coverWorker_.start(256 * 1024);

    // Automatically persist rotated NetEase/QQ session tokens back to vault.fnx and hot-sync folia-sys!
    auto onAuthRotated = [this]() {
        ioWorker_.post([this]() { saveVault(); });
    };
    neteaseSource_->setOnCredentialUpdated(onAuthRotated);
    qqSource_->setOnCredentialUpdated(onAuthRotated);

    loadVault();
    reloadCustomBackgroundAsync(false);

    audio_.setOnTrackEnded([this]() {
        if (bgConnected_) return;
        if (loopMode_ == LoopMode::One) {
            auto t = currentTrack();
            if (t) playTrackNow(*t);
        } else {
            nextTrack();
        }
    });
    audio_.setOnStreamNeedRecover([this](double resumePosSec, bool urlExpired) {
        if (bgConnected_) return;
        recoverForegroundTrackAt(resumePosSec, urlExpired, false);
    });
    audio_.init();

    // Non-blocking probe for Atmosphère folia-sys background daemon.
    // On real Switch with folia-sys enabled, seamlessly hands off playback so exiting FoliaNX
    // or launching games keeps music playing; on emulators / standalone NRO, falls back to audio_.
    bgConnected_ = bgClient_.connect();
    if (bgConnected_) {
        if (bgClient_.getStatus(bgStatus_)) {
            bgSmoothPosSec_ = bgStatus_.positionSec;
            loopMode_ = static_cast<LoopMode>(std::clamp<int>(bgStatus_.loopMode, 0, 2));
            if (bgStatus_.version >= 4) {
                cacheLimitMb_ = bgStatus_.cacheLimitMb;
            }
            importBgQueueSnapshot();
        }
        bgClient_.setAudioQuality(static_cast<std::uint32_t>(preferredQuality_));
        bgClient_.setLyricOffsetMs(lyricOffsetMs_);
    } else {
        ioWorker_.post([this]() { ensureLocalCacheInitialized(); });
    }

    // Scan local SD & load active home cards (queued after vault cookie restore on FIFO ioWorker_)
    rescanLocalLibraryAsync();
    refreshCurrentHomeViewAsync();
    return true;
}

void FoliaAppController::shutdown() {
    if (screenOffMode_) setScreenOffMode(false);
    playGeneration_.fetch_add(1, std::memory_order_acq_rel);
    homeGeneration_.fetch_add(1, std::memory_order_acq_rel);
    detailGeneration_.fetch_add(1, std::memory_order_acq_rel);
    coverWorker_.stop();
    playWorker_.stop();
    ioWorker_.stop();
    // Disconnect from folia-sys WITHOUT stopping it so background playback continues seamlessly!
    bgClient_.disconnect();
    bgConnected_ = false;
    audio_.shutdown();
    saveVault();
}

int FoliaAppController::lookupOrRequestCover(const std::string& url) {
    if (url.empty() || !http_) return 0;
    auto it = coverCache_.find(url);
    if (it != coverCache_.end()) {
        return it->second;
    }
    if (coverRequested_.count(url) > 0) return 0;
    if (coverRequested_.size() > 256) {
        coverRequested_.clear();
    }
    coverRequested_.insert(url);

    coverWorker_.post([this, url]() {
        std::string fetchUrl = url;
        if (fetchUrl.find("music.126.net") != std::string::npos && fetchUrl.find('?') == std::string::npos) {
            fetchUrl += "?param=256y256";
        }
        auto doFetch = [&](const std::string& targetUrl) {
            HttpRequest req;
            req.url = targetUrl;
            req.timeoutMs = 7000;
            req.headers["Accept"] = "image/jpeg, image/png, image/gif, */*;q=0.5";
            if (targetUrl.find("gtimg.cn") != std::string::npos || targetUrl.find("y.qq.com") != std::string::npos) {
                req.headers["Referer"] = "https://y.qq.com/";
            } else if (targetUrl.find("126.net") != std::string::npos || targetUrl.find("163.com") != std::string::npos) {
                req.headers["Referer"] = "https://music.163.com/";
            }
            return http_->send(req);
        };

        auto resp = doFetch(fetchUrl);
        // Some legacy Tencent/WeChat avatar hosts only answer over HTTP
        if ((!resp.ok() || resp.body.empty()) &&
            fetchUrl.rfind("https://", 0) == 0 &&
            (fetchUrl.find("qlogo.cn") != std::string::npos || fetchUrl.find("qpic.cn") != std::string::npos)) {
            resp = doFetch("http://" + fetchUrl.substr(8));
        }
        if (!resp.ok() || resp.body.empty()) return;

        DecodedCoverPixels decoded;
        decoded.url = url;
        if (!decodeImageToRgba(
                reinterpret_cast<const std::uint8_t*>(resp.body.data()),
                resp.body.size(),
                decoded)) {
            return;
        }

        std::lock_guard<std::mutex> lock(stateMutex_);
        if (pendingThumbCovers_.size() < 24) {
            pendingThumbCovers_.push_back(std::move(decoded));
        }
    });
    return 0;
}

void FoliaAppController::tickOnUiThread(NVGcontext* vg, float dtSec) {
    // 1. Upload newly decoded current-track cover, QR image, and up to 2 thumbnail covers per frame
    std::optional<DecodedCoverPixels> incomingCover;
    std::optional<DecodedCoverPixels> incomingCustomBg;
    std::vector<DecodedCoverPixels> incomingThumbs;
    bool needQrTextureUpdate = false;
    std::uint64_t targetQrGen = 0;
    std::string qrUrlToRender;
    std::vector<std::uint8_t> qrBytesToDecode;
    bool pollActive = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (pendingCover_) {
            incomingCover = std::move(pendingCover_);
            pendingCover_.reset();
        }
        if (pendingCustomBg_) {
            incomingCustomBg = std::move(pendingCustomBg_);
            pendingCustomBg_.reset();
        }
        for (int i = 0; i < 2 && !pendingThumbCovers_.empty(); ++i) {
            incomingThumbs.push_back(std::move(pendingThumbCovers_.front()));
            pendingThumbCovers_.pop_front();
        }
        if (qrTextureGen_ != uploadedQrGen_) {
            needQrTextureUpdate = true;
            targetQrGen = qrTextureGen_;
            if (qrSession_.provider != QrLoginProvider::None &&
                (qrSession_.status == QrLoginStatus::WaitingScan || qrSession_.status == QrLoginStatus::WaitingConfirm)) {
                qrUrlToRender = qrSession_.qrUrl;
                qrBytesToDecode = qrSession_.qrImageBytes;
            }
        }
        pollActive = qrPollingActive_;
    }

    if (incomingCover && vg && incomingCover->width > 0 && incomingCover->height > 0) {
        if (coverNvgHandle_ > 0) {
            nvgDeleteImage(vg, coverNvgHandle_);
            coverNvgHandle_ = 0;
        }
        coverNvgHandle_ = nvgCreateImageRGBA(
            vg, incomingCover->width, incomingCover->height, 0, incomingCover->rgba.data());
        targetPalette_ = incomingCover->extractedPalette;

        // Build compact 64x64 center-cropped RGBA buffer for real cover-sampled GL background shaders
        constexpr int kSoftDim = 64;
        coverSoftRgba64_.assign(static_cast<std::size_t>(kSoftDim) * kSoftDim * 4, 255);
        const int sw = incomingCover->width;
        const int sh = incomingCover->height;
        const int side = std::min(sw, sh);
        const int ox = (sw - side) / 2;
        const int oy = (sh - side) / 2;
        for (int y = 0; y < kSoftDim; ++y) {
            const int sy = std::clamp(oy + (y * side) / kSoftDim, 0, sh - 1);
            for (int x = 0; x < kSoftDim; ++x) {
                const int sx = std::clamp(ox + (x * side) / kSoftDim, 0, sw - 1);
                const std::size_t si = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(sw) + static_cast<std::size_t>(sx)) * 4;
                const std::size_t di = (static_cast<std::size_t>(y) * static_cast<std::size_t>(kSoftDim) + static_cast<std::size_t>(x)) * 4;
                coverSoftRgba64_[di + 0] = incomingCover->rgba[si + 0];
                coverSoftRgba64_[di + 1] = incomingCover->rgba[si + 1];
                coverSoftRgba64_[di + 2] = incomingCover->rgba[si + 2];
                coverSoftRgba64_[di + 3] = 255;
            }
        }
        ++coverSoftRev_;
    }

    if (incomingCustomBg && incomingCustomBg->width > 0 && incomingCustomBg->height > 0 &&
        incomingCustomBg->rgba.size() == static_cast<std::size_t>(incomingCustomBg->width) * static_cast<std::size_t>(incomingCustomBg->height) * 4) {
        customBgW_ = incomingCustomBg->width;
        customBgH_ = incomingCustomBg->height;
        customBgRgba_ = std::move(incomingCustomBg->rgba);
        customBgLoadedLabel_ = incomingCustomBg->url;
        ++customBgRev_;
    }

    if (vg) {
        const std::string pinnedNcmAvatar = neteaseSource_ ? neteaseSource_->getAccount().avatarUrl : std::string();
        const std::string pinnedQqAvatar = qqSource_ ? qqSource_->getAccount().avatarUrl : std::string();
        for (const auto& thumb : incomingThumbs) {
            if (thumb.url.empty() || thumb.width <= 0 || thumb.height <= 0) continue;
            if (coverCache_.count(thumb.url) > 0) continue;
            int handle = nvgCreateImageRGBA(vg, thumb.width, thumb.height, 0, thumb.rgba.data());
            if (handle > 0) {
                coverCache_[thumb.url] = handle;
                coverCacheOrder_.push_back(thumb.url);
                std::size_t guard = coverCacheOrder_.size();
                while (coverCacheOrder_.size() > kMaxCoverCacheEntries && guard-- > 0) {
                    const std::string oldest = coverCacheOrder_.front();
                    coverCacheOrder_.pop_front();
                    if ((!pinnedNcmAvatar.empty() && oldest == pinnedNcmAvatar) ||
                        (!pinnedQqAvatar.empty() && oldest == pinnedQqAvatar)) {
                        coverCacheOrder_.push_back(oldest);
                        continue;
                    }
                    auto oit = coverCache_.find(oldest);
                    if (oit != coverCache_.end()) {
                        if (oit->second > 0) nvgDeleteImage(vg, oit->second);
                        coverCache_.erase(oit);
                    }
                    coverRequested_.erase(oldest);
                }
            }
        }
    }

    if (needQrTextureUpdate && vg) {
        if (qrNvgHandle_ > 0) {
            nvgDeleteImage(vg, qrNvgHandle_);
            qrNvgHandle_ = 0;
        }
        if (!qrBytesToDecode.empty()) {
            int w = 0, h = 0, comp = 0;
            unsigned char* pixels = stbi_load_from_memory(
                qrBytesToDecode.data(), static_cast<int>(qrBytesToDecode.size()), &w, &h, &comp, 4);
            if (pixels && w > 0 && h > 0) {
                qrNvgHandle_ = nvgCreateImageRGBA(vg, w, h, NVG_IMAGE_NEAREST, pixels);
                stbi_image_free(pixels);
            }
        } else if (!qrUrlToRender.empty()) {
            qrNvgHandle_ = createQrCodeNvgImage(vg, qrUrlToRender, 6);
        }
        uploadedQrGen_ = targetQrGen;
    }

    // 2. Smoothly blend Fluid background & typography theme colors
    currentPalette_ = ColorExtractor::blendPalette(currentPalette_, targetPalette_, dtSec, 2.6f);

    // 3. Periodically poll active QR login (NetEase / QQ / WeChat every 2.0 seconds)
    if (pollActive) {
        qrPollTimer_ += dtSec;
        if (qrPollTimer_ >= 2.0f) {
            qrPollTimer_ = 0.0f;
            pollActiveQrIfActive();
        }
    }

    // 4. Synchronize playback state, beat energy & track changes with folia-sys when connected
    if (bgConnected_) {
        pollBgServiceOnUi(dtSec);
    }

    // 5. Periodic session keep-alive every 45 min (matches upstream keepQqSessionFresh before 6h expiry window)
    sessionKeepAliveTimer_ += dtSec;
    if (sessionKeepAliveTimer_ >= 2700.0f) {
        sessionKeepAliveTimer_ = 0.0f;
        ioWorker_.post([this]() {
            neteaseSource_->ensureSessionFresh(false);
            qqSource_->ensureSessionFresh(false);
        });
    }
}

void FoliaAppController::importBgQueueSnapshot() {
    if (!bgConnected_) return;
    std::string qJson;
    if (!bgClient_.getQueueJson(qJson)) return;
    auto tracks = deserializeQueueFromBg(qJson);
    if (tracks.empty()) return;

    const int idx = std::clamp(bgStatus_.queueIndex, 0, static_cast<int>(tracks.size()) - 1);
    Track activeTrack = tracks[idx];
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        queue_ = std::move(tracks);
        queueIndex_ = idx;
        if (bgStatus_.statusMessage[0]) statusBanner_ = bgStatus_.statusMessage;
        currentStream_.actualQuality = static_cast<AudioQuality>(std::clamp<int>(bgStatus_.audioQuality, 0, 4));
        currentStream_.bitrateKbps = bgStatus_.bitrateKbps;
        currentStream_.isTrial = (bgStatus_.isTrial != 0);
        gen = playGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    lastSyncedBgRev_ = bgStatus_.queueRevision;
    lastSyncedBgTrackId_ = activeTrack.id + "|" + activeTrack.title;
    playWorker_.post([this, activeTrack, gen]() { fetchCoverAndLyricsWorker(activeTrack, gen); }, true);
}

void FoliaAppController::pollBgServiceOnUi(float dtSec) {
    // Smooth 60fps decay on background drum envelopes so beat FX stay buttery smooth between IPC polls
    const float dt = std::clamp(dtSec, 0.001f, 0.08f);
    bgKickEnv_     *= std::exp(-dt * 8.5f);
    bgSnareEnv_    *= std::exp(-dt * 10.0f);
    bgHihatEnv_    *= std::exp(-dt * 13.0f);
    bgBeatEnv_     *= std::exp(-dt * 6.5f);
    bgDownbeatEnv_ *= std::exp(-dt * 4.2f);
    bgSinceBeatSec_ = std::min(4.0f, bgSinceBeatSec_ + dt);
    if (static_cast<BgPlayState>(bgStatus_.playState) == BgPlayState::Playing) {
        const float period = 60.0f / std::clamp(bgEstimatedBpm_, 68.0f, 180.0f);
        bgBeatPhase_ += dt / period;
        while (bgBeatPhase_ >= 1.0f) bgBeatPhase_ -= 1.0f;
    }

    if (bgSeekHoldTimer_ > 0.0f) {
        bgSeekHoldTimer_ = std::max(0.0f, bgSeekHoldTimer_ - dtSec);
    }

    if (static_cast<BgPlayState>(bgStatus_.playState) == BgPlayState::Playing) {
        bgSmoothPosSec_ += static_cast<double>(dtSec);
        if (bgStatus_.durationSec > 0.5 && bgSmoothPosSec_ > bgStatus_.durationSec) {
            bgSmoothPosSec_ = bgStatus_.durationSec;
        }
    }

    bgPollTimer_ += dtSec;
    if (bgPollTimer_ < 0.05f) return; // 20Hz lightweight IPC poll for snappy beat/drum sync
    bgPollTimer_ = 0.0f;

    if (pendingBgVaultReload_.exchange(false, std::memory_order_acq_rel)) {
        bgClient_.reloadVault();
    }

    BgStatus st{};
    if (!bgClient_.getStatus(st)) {
        bgConnected_ = bgClient_.isConnected();
        return;
    }
    const bool bgStatusMsgChanged =
        (std::strncmp(bgStatus_.statusMessage, st.statusMessage, sizeof(st.statusMessage)) != 0);
    bgStatus_ = st;
    if (st.version >= 5 && static_cast<BgPlayState>(st.playState) == BgPlayState::Playing) {
        bgKickEnv_     = std::max(bgKickEnv_, std::clamp(st.kickEnergy, 0.0f, 1.0f));
        bgSnareEnv_    = std::max(bgSnareEnv_, std::clamp(st.snareEnergy, 0.0f, 1.0f));
        bgHihatEnv_    = std::max(bgHihatEnv_, std::clamp(st.hihatEnergy, 0.0f, 1.0f));
        bgBeatEnv_     = std::max(bgBeatEnv_, std::clamp(st.beatImpact, 0.0f, 1.0f));
        bgDownbeatEnv_ = std::max(bgDownbeatEnv_, std::clamp(st.downbeatImpact, 0.0f, 1.0f));
        if (st.beatCount != bgLastBeatCount_) {
            const std::uint32_t deltaBeats = (st.beatCount > bgLastBeatCount_) ? (st.beatCount - bgLastBeatCount_) : 1u;
            bgLastBeatCount_ = st.beatCount;
            bgBeatEnv_ = std::max(bgBeatEnv_, 0.55f);
            if (bgSinceBeatSec_ >= 0.24f && bgSinceBeatSec_ <= 1.80f && deltaBeats <= 2u) {
                float instBpm = (60.0f * static_cast<float>(deltaBeats)) / bgSinceBeatSec_;
                while (instBpm < 68.0f) instBpm *= 2.0f;
                while (instBpm > 180.0f) instBpm *= 0.5f;
                bgEstimatedBpm_ += (std::clamp(instBpm, 68.0f, 180.0f) - bgEstimatedBpm_) * 0.25f;
            }
            bgSinceBeatSec_ = 0.0f;
            bgBarBeatIdx_ = static_cast<std::uint8_t>((bgBarBeatIdx_ + deltaBeats) % 4u);
            const float phaseErr = (bgBeatPhase_ > 0.5f) ? (1.0f - bgBeatPhase_) : -bgBeatPhase_;
            bgBeatPhase_ += phaseErr * 0.50f;
            if (bgBeatPhase_ < 0.0f) bgBeatPhase_ += 1.0f;
            if (bgBeatPhase_ >= 1.0f) bgBeatPhase_ -= 1.0f;
        }
    }

    // Smooth clock convergence with anti-bounce Seek hold window (eliminates seek snap-back & 0.35s drift!)
    if (bgSeekHoldTimer_ <= 0.0f) {
        if (static_cast<BgPlayState>(st.playState) != BgPlayState::Playing) {
            bgSmoothPosSec_ = st.positionSec;
        } else {
            const double err = st.positionSec - bgSmoothPosSec_;
            if (std::abs(err) > 0.60) {
                bgSmoothPosSec_ = st.positionSec; // External seek (e.g. from FoliaNX.ovl): snap immediately
            } else {
                bgSmoothPosSec_ += err * 0.35;    // Gentle convergence keeps lyric clock within <50ms of heard audio
            }
        }
    }
    loopMode_ = static_cast<LoopMode>(std::clamp<int>(st.loopMode, 0, 2));
    if (st.version >= 4) {
        cacheLimitMb_ = st.cacheLimitMb;
    }

    const std::string trackKey = std::string(st.trackId) + "|" + std::string(st.title);
    if (st.queueRevision != lastSyncedBgRev_ || (st.queueCount > 0 && trackKey != lastSyncedBgTrackId_)) {
        importBgQueueSnapshot();
    } else if (st.queueCount > 0) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (st.queueIndex >= 0 && st.queueIndex < static_cast<int>(queue_.size())) {
            queueIndex_ = st.queueIndex;
        }
        currentStream_.actualQuality = static_cast<AudioQuality>(std::clamp<int>(st.audioQuality, 0, 4));
        currentStream_.bitrateKbps = st.bitrateKbps;
        currentStream_.isTrial = (st.isTrial != 0);
        if (bgStatusMsgChanged && st.statusMessage[0]) {
            statusBanner_ = st.statusMessage;
        }
    }
}

double FoliaAppController::playbackPositionSec() const {
    return bgConnected_ ? bgSmoothPosSec_ : audio_.currentTimeSec();
}

double FoliaAppController::playbackDurationSec() const {
    return bgConnected_ ? bgStatus_.durationSec : audio_.durationSec();
}

bool FoliaAppController::isPlaybackPlaying() const {
    if (bgConnected_) {
        return static_cast<BgPlayState>(bgStatus_.playState) == BgPlayState::Playing;
    }
    return audio_.isPlaying();
}

bool FoliaAppController::isPlaybackPaused() const {
    if (bgConnected_) {
        const auto s = static_cast<BgPlayState>(bgStatus_.playState);
        return s != BgPlayState::Playing;
    }
    return audio_.isPaused();
}

BgNetState FoliaAppController::playbackNetState() const {
    if (bgConnected_) {
        return static_cast<BgNetState>(bgStatus_.netState);
    }
    return audio_.netState();
}

std::uint8_t FoliaAppController::playbackBufferPercent() const {
    if (bgConnected_) {
        return bgStatus_.bufferPercent;
    }
    return audio_.bufferPercent();
}

std::uint8_t FoliaAppController::playbackRetryCount() const {
    if (bgConnected_) {
        return bgStatus_.retryCount;
    }
    return audio_.retryCount();
}

std::uint16_t FoliaAppController::playbackNetSpeedKBps() const {
    if (bgConnected_) {
        return bgStatus_.netSpeedKBps;
    }
    return audio_.netSpeedKBps();
}

void FoliaAppController::ensureLocalCacheInitialized() {
    if (localCacheInited_.exchange(true, std::memory_order_acq_rel)) return;
    localCache_.init("sdmc:/switch/FoliaNX/cache");
    localCache_.setLimitMb(cacheLimitMb_);
}

std::uint32_t FoliaAppController::cacheLimitMb() const {
    if (bgConnected_ && bgStatus_.version >= 4) {
        return bgStatus_.cacheLimitMb;
    }
    return cacheLimitMb_;
}

std::uint32_t FoliaAppController::cacheUsedMb() const {
    if (bgConnected_ && bgStatus_.version >= 4) {
        return bgStatus_.cacheUsedMb;
    }
    if (!localCacheInited_.load(std::memory_order_acquire)) return 0;
    const AudioCacheStats st = localCache_.stats();
    std::uint32_t mb = static_cast<std::uint32_t>((st.usedBytes + (512u * 1024u)) / (1024u * 1024u));
    if (mb == 0 && st.usedBytes > 0) mb = 1;
    return mb;
}

std::uint32_t FoliaAppController::cacheTrackCount() const {
    if (bgConnected_ && bgStatus_.version >= 4) {
        return bgStatus_.cacheTrackCount;
    }
    if (!localCacheInited_.load(std::memory_order_acquire)) return 0;
    return localCache_.stats().trackCount;
}

void FoliaAppController::cycleCacheLimitMb() {
    const std::uint32_t next = AudioCacheManager::nextLimitTierMb(cacheLimitMb(), 1);
    cacheLimitMb_ = next;
    if (bgConnected_) {
        bgStatus_.cacheLimitMb = next;
        bgClient_.setCacheLimitMb(next);
    } else {
        ioWorker_.post([this, next]() {
            ensureLocalCacheInitialized();
            localCache_.setLimitMb(next);
        });
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusBanner_ = "音频缓存上限已设为: " + AudioCacheManager::formatLimitLabel(next);
    }
    saveVault();
}

void FoliaAppController::clearAudioCache() {
    if (bgConnected_) {
        bgClient_.clearAudioCache();
        bgStatus_.cacheUsedMb = 0;
        bgStatus_.cacheTrackCount = 0;
    } else {
        ioWorker_.post([this]() {
            ensureLocalCacheInitialized();
            localCache_.clearAll();
        });
    }
    std::lock_guard<std::mutex> lock(stateMutex_);
    statusBanner_ = "已清空本地音频缓存";
}

AudioBands FoliaAppController::playbackBands() const {
    if (bgConnected_) {
        AudioBands b;
        b.bass = bgStatus_.bassEnergy;
        b.mid = bgStatus_.midEnergy;
        b.treble = bgStatus_.highEnergy;
        b.peakPower = bgStatus_.rmsEnergy;
        b.kickEnergy = bgKickEnv_;
        b.snareEnergy = bgSnareEnv_;
        b.hihatEnergy = bgHihatEnv_;
        b.beatImpact = bgBeatEnv_;
        b.downbeatImpact = bgDownbeatEnv_;
        b.vocalEnergy = std::clamp(bgStatus_.midEnergy * 0.85f + bgSnareEnv_ * 0.15f, 0.0f, 1.0f);
        b.bpm = bgEstimatedBpm_;
        b.beatPhase = bgBeatPhase_;
        b.barBeatIndex = bgBarBeatIdx_;
        b.beatCount = bgLastBeatCount_;
        for (std::size_t i = 0; i < AudioBands::kSpectrumBins; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(AudioBands::kSpectrumBins - 1);
            const float w = (u < 0.33f) ? b.bass : (u < 0.68f ? b.mid : b.treble);
            const float ripple = 0.72f + 0.28f * std::sin(static_cast<float>(bgSmoothPosSec_ * 5.0 + i * 0.65));
            const float kickBoost = (u < 0.22f) ? (b.kickEnergy * 0.25f) : 0.0f;
            b.bins[i] = std::clamp(w * ripple + kickBoost, 0.0f, 1.0f);
        }
        return b;
    }
    return audio_.latestBands();
}

void FoliaAppController::adjustMasterVolume(float delta) {
    if (bgConnected_) {
        const float next = std::clamp(bgStatus_.musicVolume + delta, 0.0f, 1.0f);
        bgStatus_.musicVolume = next;
        bgClient_.setMusicVolume(next);
        return;
    }
    auto dsp = audio_.getDspParams();
    dsp.volume = std::clamp(dsp.volume + delta, 0.0f, 1.0f);
    audio_.setDspParams(dsp);
}

bool FoliaAppController::pushForegroundQueueToBg(double startPosSec, bool autoPlay) {
    if (!bgConnected_) return false;

    std::vector<Track> curQ;
    int curIdx = -1;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        curQ = queue_;
        curIdx = queueIndex_;
    }
    if (curQ.empty() || curIdx < 0 || curIdx >= static_cast<int>(curQ.size())) {
        return false;
    }

    BgQueueSlice slice = buildBgQueueSlice(curQ, curIdx);
    if (slice.tracks.empty() || slice.json.empty()) return false;

    bgClient_.setAudioQuality(static_cast<std::uint32_t>(preferredQuality_));
    bgClient_.setLoopMode(static_cast<BgLoopMode>(static_cast<int>(loopMode_)));
    bgClient_.setLyricOffsetMs(lyricOffsetMs_);

    std::uint32_t outRev = 0;
    const double clampedPos = std::max(0.0, startPosSec);
    if (!bgClient_.setQueueJson(slice.json, static_cast<std::uint32_t>(slice.mappedIndex), autoPlay, clampedPos, &outRev)) {
        return false;
    }

    const Track target = slice.tracks[static_cast<std::size_t>(slice.mappedIndex)];
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        queue_ = std::move(slice.tracks);
        queueIndex_ = slice.mappedIndex;
        statusBanner_ = autoPlay ? ("已移交后台续播: " + target.title) : ("已同步队列至后台: " + target.title);
    }
    lastSyncedBgRev_ = outRev;
    lastSyncedBgTrackId_ = target.id + "|" + target.title;
    bgStatus_.queueRevision = outRev;
    bgStatus_.queueIndex = slice.mappedIndex;
    bgStatus_.queueCount = static_cast<std::int32_t>(queue_.size());
    bgStatus_.playState = static_cast<std::uint8_t>(autoPlay ? BgPlayState::Loading : BgPlayState::Idle);
    bgStatus_.positionSec = clampedPos;
    if (target.durationSec > 0.0) bgStatus_.durationSec = target.durationSec;
    bgSmoothPosSec_ = clampedPos;
    bgSeekHoldTimer_ = autoPlay ? 1.2f : 0.0f;
    bgPollTimer_ = 0.0f;
    return true;
}

bool FoliaAppController::reconnectBgSysmodule() {
    // Capture foreground playback state BEFORE touching built-in audio_ so active foreground
    // music can seamlessly hand off its exact song & timestamp to folia-sys!
    const bool fgWasPlaying = audio_.isPlaying();
    const bool fgHasActiveAudio = audio_.isPlaying() || audio_.isPaused();
    const double fgPosSec = audio_.currentTimeSec();
    const bool fgHasTrack = currentTrack().has_value();

    if (!bgConnected_) {
        bgConnected_ = bgClient_.connect();
        if (!bgConnected_) return false;
    }

    BgStatus st{};
    if (!bgClient_.getStatus(st)) {
        bgClient_.disconnect();
        bgConnected_ = false;
        return false;
    }

    bgStatus_ = st;
    bgClient_.reloadVault();
    bgClient_.setAudioQuality(static_cast<std::uint32_t>(preferredQuality_));
    bgClient_.setLyricOffsetMs(lyricOffsetMs_);

    const auto bgState = static_cast<BgPlayState>(st.playState);
    const bool bgActivelyPlaying = (bgState == BgPlayState::Playing || bgState == BgPlayState::Loading);

    if (bgActivelyPlaying) {
        // Case 1: Background is already playing/loading -> stop local engine and immediately adopt background!
        audio_.stop();
        bgSmoothPosSec_ = st.positionSec;
        bgSeekHoldTimer_ = 0.0f;
        loopMode_ = static_cast<LoopMode>(std::clamp<int>(st.loopMode, 0, 2));
    if (st.version >= 4) {
        cacheLimitMb_ = st.cacheLimitMb;
    }
        importBgQueueSnapshot();
        return true;
    }

    if (fgHasActiveAudio && fgHasTrack) {
        // Case 2: Foreground built-in engine was actively playing/paused while background is Idle/Paused
        // -> hand off Foreground's EXACT queue, song & playback second to folia-sys, then stop local engine!
        audio_.stop();
        if (pushForegroundQueueToBg(fgPosSec, fgWasPlaying)) {
            return true;
        }
    }

    // Case 3: Neither engine is actively playing -> reconcile queue without leaving UI & overlay out of sync
    audio_.stop();
    if (st.queueCount > 0) {
        const std::string trackKey = std::string(st.trackId) + "|" + std::string(st.title);
        if (!fgHasTrack || st.queueRevision != lastSyncedBgRev_ || trackKey != lastSyncedBgTrackId_) {
            bgSmoothPosSec_ = st.positionSec;
            bgSeekHoldTimer_ = 0.0f;
            loopMode_ = static_cast<LoopMode>(std::clamp<int>(st.loopMode, 0, 2));
    if (st.version >= 4) {
        cacheLimitMb_ = st.cacheLimitMb;
    }
            importBgQueueSnapshot();
        }
    } else if (fgHasTrack) {
        pushForegroundQueueToBg(0.0, false);
    }
    return true;
}

void FoliaAppController::adjustLyricOffsetMs(int deltaMs) {
    lyricOffsetMs_ += deltaMs;
    if (bgConnected_) {
        bgClient_.setLyricOffsetMs(lyricOffsetMs_);
    }
}

void FoliaAppController::toggleSurface() {
    surface_ = (surface_ == AppSurface::Home) ? AppSurface::Stage : AppSurface::Home;
}

void FoliaAppController::setHomeGroup(HomeGroup group) {
    homeGroup_ = group;
    gridMapOpen_ = false;
    collectionDetailOpen_ = false;
    if (group != HomeGroup::Settings) {
        refreshCurrentHomeViewAsync();
    }
}

void FoliaAppController::setActiveOnlineSource(SourceId src) {
    if (src != SourceId::Netease && src != SourceId::QQ) return;
    activeOnlineSource_ = src;
    gridMapOpen_ = false;
    collectionDetailOpen_ = false;
    saveVault();
    if (homeGroup_ == HomeGroup::Online) {
        refreshCurrentHomeViewAsync();
    }
}

void FoliaAppController::setOnlineSubTab(OnlineSubTab tab) {
    onlineSubTab_ = tab;
    homeGroup_ = HomeGroup::Online;
    gridMapOpen_ = false;
    if (tab == OnlineSubTab::Search) {
        collectionDetailOpen_ = true;
    } else {
        collectionDetailOpen_ = false;
        refreshCurrentHomeViewAsync();
    }
}

void FoliaAppController::closeCollectionDetail() {
    collectionDetailOpen_ = false;
    if (homeGroup_ == HomeGroup::Online && onlineSubTab_ == OnlineSubTab::Search) {
        onlineSubTab_ = OnlineSubTab::Playlists;
    }
}

void FoliaAppController::cycleVisualizerStyle(int delta) {
    int v = (static_cast<int>(visualizerStyle_) + delta) % kVisualizerStyleCount;
    if (v < 0) v += kVisualizerStyleCount;
    visualizerStyle_ = static_cast<VisualizerStyle>(v);
    saveVault();
}

void FoliaAppController::cycleBackgroundStyle() {
    int v = (static_cast<int>(backgroundStyle_) + 1) % kBackgroundStyleCount;
    backgroundStyle_ = static_cast<BackgroundStyle>(v);
    if (backgroundStyle_ == BackgroundStyle::Custom && customBgRgba_.empty()) {
        reloadCustomBackgroundAsync(false);
    }
    saveVault();
}

void FoliaAppController::cycleNomandEffect() {
    int v = (static_cast<int>(nomandEffect_) + 1) % kNomandEffectCount;
    nomandEffect_ = static_cast<NomandEffect>(v);
    saveVault();
}

void FoliaAppController::setCustomBackgroundSource(const std::string& source) {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        customBgSource_ = source;
    }
    saveVault();
    reloadCustomBackgroundAsync(true);
}

std::string FoliaAppController::customBackgroundSource() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return customBgSource_;
}

std::string FoliaAppController::customBackgroundLabel() const {
    if (!customBgLoadedLabel_.empty()) return customBgLoadedLabel_;
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!customBgSource_.empty()) return customBgSource_;
    return "sdmc:/switch/FoliaNX/background.jpg";
}

void FoliaAppController::reloadCustomBackgroundAsync(bool userTriggered) {
    std::string configured;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        configured = customBgSource_;
    }
    coverWorker_.post([this, configured, userTriggered]() {
        std::vector<std::uint8_t> bytes;
        std::string label;

        auto tryReadFile = [&](const std::string& path) -> bool {
            std::ifstream ifs(path, std::ios::binary | std::ios::ate);
            if (!ifs) return false;
            const auto sz = ifs.tellg();
            if (sz < 16 || sz > 12 * 1024 * 1024) return false;
            ifs.seekg(0, std::ios::beg);
            bytes.resize(static_cast<std::size_t>(sz));
            if (!ifs.read(reinterpret_cast<char*>(bytes.data()), sz)) {
                bytes.clear();
                return false;
            }
            const auto slash = path.find_last_of("/\\");
            label = (slash != std::string::npos) ? path.substr(slash + 1) : path;
            return true;
        };

        bool loaded = false;
        if (!configured.empty()) {
            if ((configured.rfind("http://", 0) == 0 || configured.rfind("https://", 0) == 0) && http_) {
                HttpRequest req;
                req.method = "GET";
                req.url = configured;
                req.timeoutMs = 8000;
                auto resp = http_->send(req);
                if (resp.ok() && resp.body.size() >= 16 && resp.body.size() <= 12 * 1024 * 1024) {
                    bytes.assign(resp.body.begin(), resp.body.end());
                    label = "网络自定义壁纸";
                    loaded = true;
                }
            } else {
                loaded = tryReadFile(configured);
            }
        }

        if (!loaded) {
            static const char* kCandidates[] = {
                "sdmc:/switch/FoliaNX/background.jpg",
                "sdmc:/switch/FoliaNX/background.png",
                "sdmc:/switch/FoliaNX/background.jpeg",
                "sdmc:/switch/FoliaNX/bg.jpg",
                "sdmc:/switch/FoliaNX/bg.png",
                "sdmc:/music/background.jpg",
                "sdmc:/music/background.png",
            };
            for (const char* p : kCandidates) {
                if (tryReadFile(p)) {
                    loaded = true;
                    break;
                }
            }
        }

        if (loaded && !bytes.empty()) {
            DecodedCoverPixels decoded;
            decoded.url = label;
            if (decodeWallpaperToRgba(bytes.data(), bytes.size(), decoded) ||
                decodeImageToRgba(bytes.data(), bytes.size(), decoded)) {
                std::lock_guard<std::mutex> lock(stateMutex_);
                pendingCustomBg_ = std::move(decoded);
                if (userTriggered) {
                    statusBanner_ = "已载入自定义背景: " + label;
                }
                return;
            }
        }

        if (userTriggered) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusBanner_ = "未找到壁纸，请放入 sdmc:/switch/FoliaNX/background.jpg 或输入图片链接";
        }
    });
}

void FoliaAppController::toggleDaylightMode() {
    daylightMode_ = !daylightMode_;
    targetPalette_ = ColorExtractor::defaultPalette(daylightMode_);
    saveVault();
}

void FoliaAppController::toggleUiSound() {
    uiSoundEnabled_ = !uiSoundEnabled_;
    audio_.setUiSoundEnabled(uiSoundEnabled_);
    if (uiSoundEnabled_) {
        audio_.playUiSound(UiSound::Click);
    }
    saveVault();
}

void FoliaAppController::setScreenOffMode(bool off) {
    screenOffMode_ = off;
#if defined(__SWITCH__)
    if (off) {
        lblSwitchBacklightOff(0);
    } else {
        lblSwitchBacklightOn(0);
    }
#endif
}

void FoliaAppController::cycleAudioQuality() {
    switch (preferredQuality_) {
        case AudioQuality::Standard: preferredQuality_ = AudioQuality::ExHigh; break;
        case AudioQuality::Higher:   preferredQuality_ = AudioQuality::ExHigh; break;
        case AudioQuality::ExHigh:   preferredQuality_ = AudioQuality::Lossless; break;
        case AudioQuality::Lossless: preferredQuality_ = AudioQuality::HiRes; break;
        case AudioQuality::HiRes:    preferredQuality_ = AudioQuality::Standard; break;
    }
    if (bgConnected_) {
        bgClient_.setAudioQuality(static_cast<std::uint32_t>(preferredQuality_));
    }
    saveVault();
}

void FoliaAppController::cycleLoopMode() {
    switch (loopMode_) {
        case LoopMode::All:     loopMode_ = LoopMode::One; break;
        case LoopMode::One:     loopMode_ = LoopMode::Shuffle; break;
        case LoopMode::Shuffle: loopMode_ = LoopMode::All; break;
    }
    if (bgConnected_) {
        bgClient_.setLoopMode(static_cast<BgLoopMode>(static_cast<int>(loopMode_)));
    }
}

void FoliaAppController::playQueue(const std::vector<Track>& tracks, int startIndex) {
    if (tracks.empty()) return;
    int idx = std::clamp(startIndex, 0, static_cast<int>(tracks.size()) - 1);

    // Do NOT interrupt or restart from 00:00 if the user clicked the exact track already playing/loading/paused!
    const Track& clicked = tracks[static_cast<std::size_t>(idx)];
    const auto cur = currentTrack();
    if (cur && isSameTrack(*cur, clicked)) {
        const BgNetState nsNow = playbackNetState();
        const bool hasNetErr = (nsNow == BgNetState::NetError || nsNow == BgNetState::StreamError);
        const bool isActivePlaying = isPlaybackPlaying();
        const bool isActiveLoading = bgConnected_
            ? (static_cast<BgPlayState>(bgStatus_.playState) == BgPlayState::Loading)
            : (audio_.state() == PlaybackState::Loading);
        const bool isActivePaused = bgConnected_
            ? (static_cast<BgPlayState>(bgStatus_.playState) == BgPlayState::Paused)
            : (audio_.state() == PlaybackState::Paused);

        if ((isActivePlaying || isActiveLoading) && !hasNetErr) {
            return;
        }
        if (isActivePaused && !hasNetErr) {
            togglePause();
            return;
        }
        if (hasNetErr) {
            // Clicked the same failed track -> resume at frozen position instead of restarting from 00:00!
            togglePause();
            return;
        }
    }

    if (bgConnected_) {
        BgQueueSlice slice = buildBgQueueSlice(tracks, idx);
        std::uint32_t outRev = 0;
        if (!slice.tracks.empty() && !slice.json.empty() &&
            bgClient_.setQueueJson(slice.json, static_cast<std::uint32_t>(slice.mappedIndex), true, 0.0, &outRev)) {
            audio_.stop(); // Guarantee local engine is silent while folia-sys plays
            Track target = slice.tracks[static_cast<std::size_t>(slice.mappedIndex)];
            std::uint64_t gen = 0;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                queue_ = std::move(slice.tracks);
                queueIndex_ = slice.mappedIndex;
                statusBanner_ = "后台播放中: " + target.title;
                gen = playGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
            }
            lastSyncedBgRev_ = outRev;
            lastSyncedBgTrackId_ = target.id + "|" + target.title;
            bgStatus_.queueRevision = outRev;
            bgStatus_.queueIndex = slice.mappedIndex;
            bgStatus_.queueCount = static_cast<std::int32_t>(queue_.size());
            bgStatus_.playState = static_cast<std::uint8_t>(BgPlayState::Loading);
            bgStatus_.positionSec = 0.0;
            if (target.durationSec > 0.0) bgStatus_.durationSec = target.durationSec;
            bgSmoothPosSec_ = 0.0;
            bgSeekHoldTimer_ = 0.8f;
            bgPollTimer_ = 0.0f;
            playWorker_.post([this, target, gen]() { fetchCoverAndLyricsWorker(target, gen); }, true);
            return;
        }
        // Explicitly disconnect before falling back to local audio_ so dual-engine split-brain can NEVER occur!
        bgClient_.disconnect();
        bgConnected_ = false;
    }

    Track target;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        queue_ = tracks;
        queueIndex_ = idx;
        target = queue_[idx];
        fgRecoverAttempts_ = 0;
        fgLastResumePosSec_ = 0.0;
        statusBanner_ = "正在解析音源: " + target.title;
        gen = playGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    playWorker_.post([this, target, gen]() { startPlaybackWorker(target, gen, 0.0, false); }, true);
}

void FoliaAppController::playQueueShuffled(const std::vector<Track>& tracks) {
    if (tracks.empty()) return;
    std::vector<Track> copy = tracks;
    std::random_device rd;
    std::mt19937 g(rd());
    std::shuffle(copy.begin(), copy.end(), g);
    playQueue(copy, 0);
}

void FoliaAppController::playTrackNow(const Track& track) {
    playQueue({track}, 0);
}

void FoliaAppController::nextTrack() {
    if (bgConnected_) {
        if (bgClient_.nextTrack()) {
            bgPollTimer_ = 0.12f; // Trigger immediate UI poll
            return;
        }
        bgConnected_ = bgClient_.isConnected();
    }
    Track next;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (queue_.empty()) return;
        if (loopMode_ == LoopMode::Shuffle && queue_.size() > 1) {
            static thread_local std::mt19937 rng(std::random_device{}());
            std::uniform_int_distribution<int> dist(0, static_cast<int>(queue_.size()) - 1);
            int pick = dist(rng);
            if (pick == queueIndex_) pick = (pick + 1) % static_cast<int>(queue_.size());
            queueIndex_ = pick;
        } else {
            queueIndex_ = (queueIndex_ + 1) % static_cast<int>(queue_.size());
        }
        next = queue_[queueIndex_];
        fgRecoverAttempts_ = 0;
        fgLastResumePosSec_ = 0.0;
        statusBanner_ = "正在切歌: " + next.title;
        gen = playGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    playWorker_.post([this, next, gen]() { startPlaybackWorker(next, gen, 0.0, false); }, true);
}

void FoliaAppController::prevTrack() {
    if (bgConnected_) {
        if (bgClient_.prevTrack()) {
            bgPollTimer_ = 0.12f;
            return;
        }
        bgConnected_ = bgClient_.isConnected();
    }
    Track prev;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (queue_.empty()) return;
        queueIndex_ = (queueIndex_ - 1 + static_cast<int>(queue_.size())) % static_cast<int>(queue_.size());
        prev = queue_[queueIndex_];
        fgRecoverAttempts_ = 0;
        fgLastResumePosSec_ = 0.0;
        statusBanner_ = "正在切歌: " + prev.title;
        gen = playGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    playWorker_.post([this, prev, gen]() { startPlaybackWorker(prev, gen, 0.0, false); }, true);
}

void FoliaAppController::togglePause() {
    if (bgConnected_) {
        if (bgClient_.playPause()) {
            bgPollTimer_ = 0.12f;
            return;
        }
        bgConnected_ = bgClient_.isConnected();
    }
    const PlaybackState st = audio_.state();
    const BgNetState ns = audio_.netState();
    if (st == PlaybackState::Error ||
        (st == PlaybackState::Paused && (ns == BgNetState::NetError || ns == BgNetState::StreamError))) {
        double p = audio_.currentTimeSec();
        if (p <= 0.5) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            p = fgLastResumePosSec_;
        }
        recoverForegroundTrackAt(p, audio_.errorKind() == BgErrorKind::UrlExpired, true);
        return;
    }
    audio_.togglePause();
}

void FoliaAppController::seekRelative(double deltaSec) {
    seekAbsolute(playbackPositionSec() + deltaSec);
}

void FoliaAppController::seekAbsolute(double targetSec) {
    const double clamped = std::max(0.0, targetSec);
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        fgLastResumePosSec_ = clamped;
    }
    if (bgConnected_) {
        if (bgClient_.seekSeconds(clamped)) {
            bgSmoothPosSec_ = clamped;
            bgStatus_.positionSec = clamped;
            bgSeekHoldTimer_ = 0.70f; // Hold target briefly so in-flight pre-seek poll never snaps progress back
            bgPollTimer_ = 0.0f;
            return;
        }
        bgConnected_ = bgClient_.isConnected();
    }
    audio_.seekTo(clamped);
}

void FoliaAppController::fetchCoverAndLyricsWorker(Track track, std::uint64_t playGen) {
    auto isStale = [&]() {
        return playGeneration_.load(std::memory_order_acquire) != playGen;
    };

    std::vector<std::uint8_t> coverBytes;
    if (track.source == SourceId::Local && !track.localPath.empty()) {
        coverBytes = LocalMusicSource::extractEmbeddedCover(track.localPath);
    } else if (!track.coverUrl.empty() && http_) {
        HttpRequest req;
        req.url = track.coverUrl;
        req.timeoutMs = 8000;
        auto resp = http_->send(req);
        if (resp.ok() && !resp.body.empty()) {
            coverBytes.assign(resp.body.begin(), resp.body.end());
        }
    }

    if (!isStale() && !coverBytes.empty()) {
        int w = 0, h = 0, comp = 0;
        unsigned char* pixels = stbi_load_from_memory(
            coverBytes.data(), static_cast<int>(coverBytes.size()), &w, &h, &comp, 4);
        if (pixels && w > 0 && h > 0) {
            DecodedCoverPixels decoded;
            decoded.width = w;
            decoded.height = h;
            decoded.rgba.assign(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
            decoded.extractedPalette = ColorExtractor::extractFromPixels(pixels, w, h, 4, daylightMode_);
            stbi_image_free(pixels);

            std::lock_guard<std::mutex> lock(stateMutex_);
            pendingCover_ = std::move(decoded);
        }
    }

    LyricDocument lyrics;
    try {
        lyrics = registry_.resolveBestLyrics(track);
    } catch (const std::exception&) {
        lyrics.sourceLabel = "暂无歌词";
    }
    if (!isStale()) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        currentLyrics_ = std::move(lyrics);
    }
}

void FoliaAppController::recoverForegroundTrackAt(double resumePosSec, bool urlExpired, bool manualTrigger) {
    Track cur;
    std::uint64_t gen = 0;
    double safePos = std::max(0.0, resumePosSec);
    int attemptNum = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (queue_.empty() || queueIndex_ < 0 || queueIndex_ >= static_cast<int>(queue_.size())) {
            return;
        }
        if (manualTrigger || audio_.healthyPlayMs() >= 8000u) {
            fgRecoverAttempts_ = 0;
        }
        if (!manualTrigger) {
            if (fgRecoverAttempts_ >= 3) {
                if (safePos > 0.5) fgLastResumePosSec_ = safePos;
                statusBanner_ = urlExpired ? "直链已过期 · 点击播放重新获取"
                                           : "网络异常 · 点击播放重试";
                audio_.setNetState(BgNetState::NetError);
                if (urlExpired) audio_.setErrorKind(BgErrorKind::UrlExpired);
                return;
            }
            ++fgRecoverAttempts_;
        }
        attemptNum = fgRecoverAttempts_;
        if (safePos > 0.5) {
            fgLastResumePosSec_ = safePos;
        } else if (fgLastResumePosSec_ > 0.5) {
            safePos = fgLastResumePosSec_;
        }
        cur = queue_[queueIndex_];
        statusBanner_ = urlExpired ? "直链已过期，正在刷新续播..." : "正在重连续播...";
        gen = playGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    audio_.setNetState(urlExpired ? BgNetState::RefreshingUrl : BgNetState::Reconnecting);
    playWorker_.post([this, cur, gen, safePos, urlExpired, manualTrigger, attemptNum]() {
        if (!manualTrigger) {
            const int waitSteps = std::clamp(attemptNum * 8, 8, 24);
            for (int i = 0; i < waitSteps; ++i) {
                if (playGeneration_.load(std::memory_order_acquire) != gen) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        startPlaybackWorker(cur, gen, safePos, true, urlExpired);
    }, true);
}

void FoliaAppController::startPlaybackWorker(
    Track track,
    std::uint64_t playGen,
    double startPosSec,
    bool isRecovery,
    bool urlExpired) {
    auto isStale = [&]() {
        return playGeneration_.load(std::memory_order_acquire) != playGen;
    };

    // Standalone foreground mode: check shared disk cache before hitting network API (even on recovery!)
    std::string cacheKey;
    if (track.source != SourceId::Local) {
        ensureLocalCacheInitialized();
        cacheKey = AudioCacheManager::makeKey(track.source, track.id, preferredQuality_);
        localCache_.setActiveKey(cacheKey);
        if (auto cachedPath = localCache_.lookupAndTouch(cacheKey)) {
            if (isStale()) return;
            StreamInfo cachedStream;
            cachedStream.url = *cachedPath;
            cachedStream.actualQuality = preferredQuality_;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                currentStream_ = cachedStream;
                currentLyrics_ = LyricDocument{};
                currentLyrics_.sourceLabel = "歌词匹配中...";
                statusBanner_ = std::string(sourceDisplayName(track.source)) + " · 缓存直播";
            }
            StreamCacheOptions cacheOpt;
            cacheOpt.isCachedLocal = true;
            audio_.playStream(cachedStream, track.durationSec, startPosSec, cacheOpt);
            fetchCoverAndLyricsWorker(std::move(track), playGen);
            return;
        }
        // Only show RefreshingUrl ("直链已过期 · 刷新续播中") when HTTP 401/403/410 actually occurred!
        audio_.setNetState(isRecovery
            ? (urlExpired ? BgNetState::RefreshingUrl : BgNetState::Reconnecting)
            : BgNetState::ResolvingUrl);
    } else if (localCacheInited_.load(std::memory_order_acquire)) {
        localCache_.setActiveKey({});
    }

    auto source = registry_.get(track.source);
    if (!source) return;

    StreamInfo stream;
    try {
        stream = source->resolveStream(track, preferredQuality_);
    } catch (const std::exception&) {
        stream.error = "音频流解析异常，请重试";
    }
    if (isStale()) return;

    if (stream.url.empty()) {
        const std::string err = stream.error.empty() ? "无法播放此歌曲" : stream.error;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusBanner_ = err;
        }
        audio_.markErrorWithKind(err, bgClassifyErrorText(err));
        return;
    }

    {
        const AccountProfile srcAcc = source->getAccount();
        std::lock_guard<std::mutex> lock(stateMutex_);
        currentStream_ = stream;
        currentLyrics_ = LyricDocument{};
        currentLyrics_.sourceLabel = "歌词匹配中...";
        if (stream.isTrial) {
            statusBanner_ = srcAcc.authExpired
                ? (std::string(sourceDisplayName(track.source)) + " · 登录已过期，当前仅试听（请重新扫码）")
                : (std::string(sourceDisplayName(track.source)) + " · 试听片段（需 VIP 会员）");
        } else {
            statusBanner_ = std::string(sourceDisplayName(track.source)) + " · " +
                audioQualityLabel(stream.actualQuality);
        }
    }

    StreamCacheOptions cacheOpt;
    if (track.source != SourceId::Local && !cacheKey.empty() &&
        !stream.isTrial && localCache_.limitMb() > 0) {
        cacheOpt.cache = &localCache_;
        cacheOpt.cacheKey = cacheKey;
    }
    audio_.playStream(stream, track.durationSec, startPosSec, std::move(cacheOpt));
    fetchCoverAndLyricsWorker(std::move(track), playGen);
}

void FoliaAppController::refreshCurrentHomeViewAsync() {
    const HomeGroup grp = homeGroup_;
    const SourceId onlineSrc = activeOnlineSource_;
    const OnlineSubTab subTab = onlineSubTab_;
    if (grp == HomeGroup::Settings) return;

    const std::uint64_t gen = homeGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        loadingHome_ = true;
        if (grp == HomeGroup::Online) {
            const char* subName = (subTab == OnlineSubTab::Playlists) ? "歌单"
                : (subTab == OnlineSubTab::Recommend ? "推荐" : "收藏专辑");
            statusBanner_ = std::string("正在加载 ") + sourceDisplayName(onlineSrc) + " · " + subName + "...";
        } else if (grp == HomeGroup::Local) {
            statusBanner_ = "正在加载本地曲库...";
        } else if (grp == HomeGroup::Navidrome) {
            statusBanner_ = "正在连接 Navidrome 曲库...";
        }
    }

    ioWorker_.post([this, grp, onlineSrc, subTab, gen]() {
        if (homeGeneration_.load(std::memory_order_acquire) != gen) return;
        std::vector<Playlist> cards;
        std::string banner;

        try {
            if (grp == HomeGroup::Local) {
                cards = localSource_->explorePlaylists();
                for (auto& c : cards) c.kind = CollectionKind::LocalFolder;
                if (cards.empty() && !localSource_->libraryTracks().empty()) {
                    Playlist all;
                    all.source = SourceId::Local;
                    all.kind = CollectionKind::LocalFolder;
                    all.id = "local:all";
                    all.name = "全部本地歌曲";
                    all.description = "sdmc:/music";
                    all.trackCount = localSource_->libraryTracks().size();
                    cards.push_back(std::move(all));
                }
                banner = "本地曲库 · " + std::to_string(localSource_->libraryTracks().size()) + " 首";
            } else if (grp == HomeGroup::Navidrome) {
                cards = navidromeSource_->explorePlaylists();
                banner = navidromeSource_->getAccount().loggedIn
                    ? ("Navidrome · " + std::to_string(cards.size()) + " 个歌单")
                    : "尚未配置 Navidrome，请前往设置页填入服务器";
            } else if (grp == HomeGroup::Online) {
                auto src = registry_.get(onlineSrc);
                if (!src) return;
                const auto acc = src->getAccount();

                if (subTab == OnlineSubTab::Playlists) {
                    if (acc.loggedIn) {
                        cards = src->getUserPlaylists();
                        if (cards.empty()) {
                            banner = std::string(sourceDisplayName(onlineSrc)) + " 暂未拉取到个人歌单（请检查登录状态或重新扫码）";
                        } else {
                            banner = std::string(sourceDisplayName(onlineSrc)) + " · " + std::to_string(cards.size()) + " 个歌单（含我喜欢/自建/收藏）";
                        }
                    } else {
                        // Guest view: show official charts/playlists with login prompt
                        cards = src->explorePlaylists();
                        banner = std::string("未登录 ") + sourceDisplayName(onlineSrc) + " · 点击右下角账号图标扫码同步个人歌单";
                    }
                } else if (subTab == OnlineSubTab::Recommend) {
                    if (acc.loggedIn) {
                        auto daily = src->getDailyRecommend();
                        if (!daily.empty()) {
                            Playlist dCard;
                            dCard.source = onlineSrc;
                            dCard.kind = CollectionKind::DailyRecommend;
                            dCard.id = "daily:recommend";
                            dCard.name = (onlineSrc == SourceId::QQ) ? "每日 30 首" : "每日推荐";
                            dCard.description = "根据你的听歌口味每日定制";
                            dCard.creator = sourceDisplayName(onlineSrc);
                            dCard.coverUrl = daily.front().coverUrl;
                            dCard.trackCount = daily.size();
                            cards.push_back(std::move(dCard));
                        }
                    }
                    auto explore = src->explorePlaylists();
                    cards.insert(cards.end(), std::make_move_iterator(explore.begin()), std::make_move_iterator(explore.end()));
                    banner = std::string(sourceDisplayName(onlineSrc)) + " · 推荐与榜单 (" + std::to_string(cards.size()) + ")";
                } else if (subTab == OnlineSubTab::Albums) {
                    if (acc.loggedIn) {
                        cards = src->getUserAlbums();
                        banner = cards.empty()
                            ? (std::string(sourceDisplayName(onlineSrc)) + " 暂无收藏专辑")
                            : (std::string(sourceDisplayName(onlineSrc)) + " · " + std::to_string(cards.size()) + " 张收藏专辑");
                    } else {
                        banner = std::string("请先登录 ") + sourceDisplayName(onlineSrc) + " 查看收藏专辑";
                    }
                }
            }
        } catch (const std::exception&) {
            banner = "曲库加载异常，请重试";
        }

        if (homeGeneration_.load(std::memory_order_acquire) != gen) return;
        std::lock_guard<std::mutex> lock(stateMutex_);
        homeCards_ = std::move(cards);
        loadingHome_ = false;
        if (!banner.empty()) statusBanner_ = banner;
    });
}

void FoliaAppController::openCollectionAsync(const Playlist& collection) {
    const std::uint64_t gen = detailGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    collectionDetailOpen_ = true;
    gridMapOpen_ = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        openedCollection_ = collection;
        detailTracks_.clear();
        detailTitle_ = collection.name;
        loadingDetail_ = true;
        statusBanner_ = "正在打开: " + collection.name;
    }

    ioWorker_.post([this, collection, gen]() {
        if (detailGeneration_.load(std::memory_order_acquire) != gen) return;
        auto src = registry_.get(collection.source);
        if (!src) return;

        try {
            std::optional<Playlist> detail;
            if (collection.source == SourceId::Local && collection.id == "local:all") {
                Playlist p = collection;
                p.tracks = localSource_->libraryTracks();
                p.trackCount = p.tracks.size();
                detail = std::move(p);
            } else {
                detail = src->getCollectionDetail(collection);
            }

            if (detailGeneration_.load(std::memory_order_acquire) != gen) return;
            std::lock_guard<std::mutex> lock(stateMutex_);
            loadingDetail_ = false;
            if (detail) {
                if (detail->name.empty()) detail->name = collection.name;
                if (detail->coverUrl.empty()) detail->coverUrl = collection.coverUrl;
                if (detail->coverUrl.empty() && !detail->tracks.empty()) {
                    detail->coverUrl = detail->tracks.front().coverUrl;
                }
                if (detail->creator.empty()) detail->creator = collection.creator;
                detail->kind = collection.kind;
                detailTracks_ = detail->tracks;
                detailTitle_ = detail->name;
                openedCollection_ = *detail;
                statusBanner_ = detail->name + " (" + std::to_string(detailTracks_.size()) + " 首)";
            } else {
                statusBanner_ = "加载失败，请检查网络或重新登录";
            }
        } catch (const std::exception&) {
            if (detailGeneration_.load(std::memory_order_acquire) != gen) return;
            std::lock_guard<std::mutex> lock(stateMutex_);
            loadingDetail_ = false;
            statusBanner_ = "集合解析异常，请重试";
        }
    });
}

void FoliaAppController::searchAsync(SourceId sourceId, const std::string& keyword) {
    if (keyword.empty()) return;
    const std::uint64_t gen = detailGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    homeGroup_ = (sourceId == SourceId::Local) ? HomeGroup::Local
        : (sourceId == SourceId::Navidrome ? HomeGroup::Navidrome : HomeGroup::Online);
    if (homeGroup_ == HomeGroup::Online) {
        activeOnlineSource_ = sourceId;
        onlineSubTab_ = OnlineSubTab::Search;
    }
    gridMapOpen_ = false;
    collectionDetailOpen_ = true;

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        Playlist searchHeader;
        searchHeader.source = sourceId;
        searchHeader.kind = CollectionKind::Playlist;
        searchHeader.name = "搜索「" + keyword + "」";
        searchHeader.creator = sourceDisplayName(sourceId);
        openedCollection_ = searchHeader;
        detailTracks_.clear();
        detailTitle_ = searchHeader.name;
        loadingDetail_ = true;
        statusBanner_ = "正在搜索: " + keyword;
    }

    ioWorker_.post([this, sourceId, keyword, gen]() {
        if (detailGeneration_.load(std::memory_order_acquire) != gen) return;
        auto src = registry_.get(sourceId);
        if (!src) return;
        try {
            auto hits = src->searchTracks(keyword, 40);
            if (detailGeneration_.load(std::memory_order_acquire) != gen) return;
            std::lock_guard<std::mutex> lock(stateMutex_);
            loadingDetail_ = false;
            detailTracks_ = std::move(hits);
            if (openedCollection_) {
                openedCollection_->trackCount = detailTracks_.size();
                if (!detailTracks_.empty()) openedCollection_->coverUrl = detailTracks_.front().coverUrl;
            }
            statusBanner_ = "找到 " + std::to_string(detailTracks_.size()) + " 首结果";
        } catch (const std::exception&) {
            if (detailGeneration_.load(std::memory_order_acquire) != gen) return;
            std::lock_guard<std::mutex> lock(stateMutex_);
            loadingDetail_ = false;
            statusBanner_ = "搜索异常，请重试";
        }
    });
}

void FoliaAppController::rescanLocalLibraryAsync() {
    ioWorker_.post([this]() {
        localSource_->rescan();
        if (homeGroup_ == HomeGroup::Local) {
            refreshCurrentHomeViewAsync();
        }
    });
}

void FoliaAppController::startNeteaseQrLoginAsync() {
    std::uint64_t sessionGen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sessionGen = ++qrSessionGen_;
        qrPollingActive_ = false;
        qrPollInFlight_ = false;
        qrSession_ = QrLoginSession{};
        qrSession_.provider = QrLoginProvider::Netease;
        qrSession_.message = "正在向网易云申请登录二维码...";
        statusBanner_ = qrSession_.message;
        ++qrTextureGen_;
    }
    ioWorker_.post([this, sessionGen]() {
        QrLoginSession s;
        try {
            s = neteaseSource_->beginQrLogin();
        } catch (const std::exception&) {
            s.provider = QrLoginProvider::Netease;
            s.status = QrLoginStatus::Error;
            s.message = "网易云二维码申请异常";
        }
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (qrSessionGen_ != sessionGen) return;
        qrSession_ = std::move(s);
        qrPollingActive_ = (qrSession_.status == QrLoginStatus::WaitingScan);
        statusBanner_ = qrSession_.message;
        ++qrTextureGen_;
    });
}

void FoliaAppController::startQqQrLoginAsync() {
    std::uint64_t sessionGen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sessionGen = ++qrSessionGen_;
        qrPollingActive_ = false;
        qrPollInFlight_ = false;
        qrSession_ = QrLoginSession{};
        qrSession_.provider = QrLoginProvider::QqMobile;
        qrSession_.message = "正在获取手机 QQ 扫码二维码...";
        statusBanner_ = qrSession_.message;
        ++qrTextureGen_;
    }
    ioWorker_.post([this, sessionGen]() {
        QrLoginSession s;
        try {
            s = qqSource_->beginQqQrLogin();
        } catch (const std::exception&) {
            s.provider = QrLoginProvider::QqMobile;
            s.status = QrLoginStatus::Error;
            s.message = "QQ 二维码获取异常";
        }
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (qrSessionGen_ != sessionGen) return;
        qrSession_ = std::move(s);
        qrPollingActive_ = (qrSession_.status == QrLoginStatus::WaitingScan);
        statusBanner_ = qrSession_.message;
        ++qrTextureGen_;
    });
}

void FoliaAppController::startWechatQrLoginAsync() {
    std::uint64_t sessionGen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sessionGen = ++qrSessionGen_;
        qrPollingActive_ = false;
        qrPollInFlight_ = false;
        qrSession_ = QrLoginSession{};
        qrSession_.provider = QrLoginProvider::QqWechat;
        qrSession_.message = "正在获取微信扫码二维码...";
        statusBanner_ = qrSession_.message;
        ++qrTextureGen_;
    }
    ioWorker_.post([this, sessionGen]() {
        QrLoginSession s;
        try {
            s = qqSource_->beginWechatQrLogin();
        } catch (const std::exception&) {
            s.provider = QrLoginProvider::QqWechat;
            s.status = QrLoginStatus::Error;
            s.message = "微信二维码获取异常";
        }
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (qrSessionGen_ != sessionGen) return;
        qrSession_ = std::move(s);
        qrPollingActive_ = (qrSession_.status == QrLoginStatus::WaitingScan);
        statusBanner_ = qrSession_.message;
        ++qrTextureGen_;
    });
}

void FoliaAppController::cancelQrLogin() {
    std::lock_guard<std::mutex> lock(stateMutex_);
    ++qrSessionGen_;
    qrPollingActive_ = false;
    qrPollInFlight_ = false;
    qrSession_ = QrLoginSession{};
    ++qrTextureGen_;
}

void FoliaAppController::pollActiveQrIfActive() {
    QrLoginProvider provider = QrLoginProvider::None;
    std::string key;
    std::uint64_t sessionGen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (!qrPollingActive_ || qrPollInFlight_ || qrSession_.key.empty()) return;
        qrPollInFlight_ = true;
        provider = qrSession_.provider;
        key = qrSession_.key;
        sessionGen = qrSessionGen_;
    }

    ioWorker_.post([this, provider, key, sessionGen]() {
        QrLoginSession next;
        try {
            if (provider == QrLoginProvider::Netease) {
                next = neteaseSource_->pollQrLogin(key);
            } else if (provider == QrLoginProvider::QqMobile) {
                next = qqSource_->pollQqQrLogin(key);
            } else if (provider == QrLoginProvider::QqWechat) {
                next = qqSource_->pollWechatQrLogin(key);
            }
        } catch (const std::exception&) {
            next.provider = provider;
            next.status = QrLoginStatus::WaitingScan;
            next.message = "轮询波动，继续等待扫码...";
        }

        bool authorized = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            qrPollInFlight_ = false;
            if (qrSessionGen_ != sessionGen) return;

            qrSession_.status = next.status;
            qrSession_.message = next.message;
            if (!next.nickname.empty()) qrSession_.nickname = next.nickname;
            statusBanner_ = next.message;

            if (next.status == QrLoginStatus::Authorized) {
                qrPollingActive_ = false;
                authorized = true;
                ++qrTextureGen_;
            } else if (next.status == QrLoginStatus::Expired || next.status == QrLoginStatus::Error) {
                qrPollingActive_ = false;
            }
        }
        if (authorized) {
            if (provider == QrLoginProvider::Netease) {
                activeOnlineSource_ = SourceId::Netease;
            } else if (provider == QrLoginProvider::QqMobile || provider == QrLoginProvider::QqWechat) {
                activeOnlineSource_ = SourceId::QQ;
            }
            saveVault();
            if (homeGroup_ == HomeGroup::Online) {
                refreshCurrentHomeViewAsync();
            }
        }
    });
}

void FoliaAppController::setNeteaseCookieAsync(const std::string& cookie) {
    if (cookie.empty()) return;
    ioWorker_.post([this, cookie]() {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusBanner_ = "正在验证网易云 Cookie...";
        }
        try {
            neteaseSource_->setAuthCookie(cookie);
            auto acc = neteaseSource_->getAccount();
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                statusBanner_ = acc.loggedIn
                    ? ("网易云已登录: " + acc.nickname)
                    : "网易云 Cookie 无效或已过期";
            }
            if (acc.loggedIn) {
                activeOnlineSource_ = SourceId::Netease;
                saveVault();
                if (homeGroup_ == HomeGroup::Online) refreshCurrentHomeViewAsync();
            }
        } catch (const std::exception&) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusBanner_ = "网易云 Cookie 验证异常";
        }
    });
}

void FoliaAppController::setQqCookieAsync(const std::string& cookie) {
    if (cookie.empty()) return;
    ioWorker_.post([this, cookie]() {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusBanner_ = "正在验证 QQ 音乐 Cookie...";
        }
        try {
            qqSource_->setAuthCookie(cookie);
            auto acc = qqSource_->getAccount();
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                statusBanner_ = acc.loggedIn
                    ? ("QQ 音乐已登录: " + acc.nickname)
                    : "QQ Cookie 缺少 uin 或 qm_keyst";
            }
            if (acc.loggedIn) {
                activeOnlineSource_ = SourceId::QQ;
                saveVault();
                if (homeGroup_ == HomeGroup::Online) refreshCurrentHomeViewAsync();
            }
        } catch (const std::exception&) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusBanner_ = "QQ Cookie 验证异常";
        }
    });
}

void FoliaAppController::logoutNetease() {
    neteaseSource_->logout();
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (qrSession_.provider == QrLoginProvider::Netease) {
            ++qrSessionGen_;
            qrPollingActive_ = false;
            qrPollInFlight_ = false;
            qrSession_ = QrLoginSession{};
            ++qrTextureGen_;
        }
        statusBanner_ = "已退出网易云账号";
    }
    saveVault();
    if (homeGroup_ == HomeGroup::Online && activeOnlineSource_ == SourceId::Netease) {
        refreshCurrentHomeViewAsync();
    }
}

void FoliaAppController::logoutQq() {
    qqSource_->logout();
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (qrSession_.provider == QrLoginProvider::QqMobile || qrSession_.provider == QrLoginProvider::QqWechat) {
            ++qrSessionGen_;
            qrPollingActive_ = false;
            qrPollInFlight_ = false;
            qrSession_ = QrLoginSession{};
            ++qrTextureGen_;
        }
        statusBanner_ = "已退出 QQ 音乐账号";
    }
    saveVault();
    if (homeGroup_ == HomeGroup::Online && activeOnlineSource_ == SourceId::QQ) {
        refreshCurrentHomeViewAsync();
    }
}

void FoliaAppController::configureNavidrome(const NavidromeConfig& cfg) {
    navidromeSource_->configure(cfg);
    ioWorker_.post([this]() {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusBanner_ = "正在测试 Navidrome 服务器连接...";
        }
        bool ok = false;
        try {
            ok = navidromeSource_->ping();
        } catch (const std::exception&) {
            ok = false;
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusBanner_ = ok ? "Navidrome 连接成功并已加密保存" : "Navidrome 连接失败，请检查地址与账号";
        }
        saveVault();
        if (ok && homeGroup_ == HomeGroup::Navidrome) {
            refreshCurrentHomeViewAsync();
        }
    });
}

void FoliaAppController::logoutNavidrome() {
    navidromeSource_->logout();
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusBanner_ = "已清除 Navidrome 服务器配置";
    }
    saveVault();
    if (homeGroup_ == HomeGroup::Navidrome) {
        refreshCurrentHomeViewAsync();
    }
}

void FoliaAppController::saveVault() {
    std::lock_guard<std::mutex> vlock(vaultMutex_);
    nlohmann::json j;
    j["netease_cookie"] = neteaseSource_->getAuthCookie();
    j["qq_cookie"] = qqSource_->getAuthCookie();
    auto navCfg = navidromeSource_->config();
    j["navidrome_url"] = navCfg.serverUrl;
    j["navidrome_user"] = navCfg.username;
    j["navidrome_pass"] = navCfg.password;
    j["active_online_source"] = (activeOnlineSource_ == SourceId::QQ) ? "qq" : "netease";
    j["quality"] = static_cast<int>(preferredQuality_);
    j["visualizer"] = static_cast<int>(visualizerStyle_);
    j["background"] = static_cast<int>(backgroundStyle_);
    j["nomand_effect"] = static_cast<int>(nomandEffect_);
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        j["custom_bg_source"] = customBgSource_;
    }
    j["daylight"] = daylightMode_;
    j["ui_sound"] = uiSoundEnabled_;
    j["lyric_offset_ms"] = lyricOffsetMs_;
    j["cache_limit_mb"] = cacheLimitMb_;
    CredentialVault::saveEncryptedFile(kVaultPath, j.dump(), kVaultLocalKey);
    if (bgConnected_) {
        pendingBgVaultReload_.store(true, std::memory_order_release);
    }
}

void FoliaAppController::loadVault() {
    auto plain = CredentialVault::loadEncryptedFile(kVaultPath, kVaultLocalKey);
    if (!plain) return;
    auto j = nlohmann::json::parse(*plain, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;

    if (jsonStr(j, "active_online_source") == "qq") {
        activeOnlineSource_ = SourceId::QQ;
    } else {
        activeOnlineSource_ = SourceId::Netease;
    }

    std::string ncmCookie = jsonStr(j, "netease_cookie");
    if (!ncmCookie.empty()) {
        ioWorker_.post([this, ncmCookie]() {
            neteaseSource_->setAuthCookie(ncmCookie);
        });
    }
    std::string qqCookie = jsonStr(j, "qq_cookie");
    if (!qqCookie.empty()) {
        ioWorker_.post([this, qqCookie]() {
            qqSource_->setAuthCookie(qqCookie);
        });
    }
    NavidromeConfig navCfg;
    navCfg.serverUrl = jsonStr(j, "navidrome_url");
    navCfg.username = jsonStr(j, "navidrome_user");
    navCfg.password = jsonStr(j, "navidrome_pass");
    if (!navCfg.serverUrl.empty() && !navCfg.username.empty() && !navCfg.password.empty()) {
        navidromeSource_->configure(navCfg);
        ioWorker_.post([this]() {
            navidromeSource_->ping();
        });
    }

    preferredQuality_ = static_cast<AudioQuality>(std::clamp(jsonInt(j, "quality", 2), 0, 4));
    visualizerStyle_ = static_cast<VisualizerStyle>(std::clamp(jsonInt(j, "visualizer", 0), 0, kVisualizerStyleCount - 1));
    backgroundStyle_ = static_cast<BackgroundStyle>(std::clamp(jsonInt(j, "background", 0), 0, kBackgroundStyleCount - 1));
    nomandEffect_ = static_cast<NomandEffect>(std::clamp(jsonInt(j, "nomand_effect", 0), 0, kNomandEffectCount - 1));
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        customBgSource_ = jsonStr(j, "custom_bg_source");
    }
    daylightMode_ = jsonBool(j, "daylight", false);
    if (daylightMode_) {
        targetPalette_ = ColorExtractor::defaultPalette(true);
        currentPalette_ = targetPalette_;
    }
    uiSoundEnabled_ = jsonBool(j, "ui_sound", true);
    audio_.setUiSoundEnabled(uiSoundEnabled_);
    lyricOffsetMs_ = jsonInt(j, "lyric_offset_ms", 0);
    cacheLimitMb_ = static_cast<std::uint32_t>(std::max(0, jsonInt(j, "cache_limit_mb", 512)));
}

std::optional<Track> FoliaAppController::currentTrack() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (queueIndex_ < 0 || queueIndex_ >= static_cast<int>(queue_.size())) return std::nullopt;
    return queue_[queueIndex_];
}

std::vector<Track> FoliaAppController::queueSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return queue_;
}

int FoliaAppController::queueIndex() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return queueIndex_;
}

LyricDocument FoliaAppController::currentLyricsSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return currentLyrics_;
}

StreamInfo FoliaAppController::currentStreamSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return currentStream_;
}

std::vector<Playlist> FoliaAppController::homeCardsSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return homeCards_;
}

std::optional<Playlist> FoliaAppController::openedCollectionSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return openedCollection_;
}

std::vector<Track> FoliaAppController::detailTracksSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return detailTracks_;
}

std::string FoliaAppController::detailTitleSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return detailTitle_;
}

bool FoliaAppController::isLoadingHome() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return loadingHome_;
}

bool FoliaAppController::isLoadingDetail() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return loadingDetail_;
}

std::string FoliaAppController::statusBannerSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return statusBanner_;
}

QrLoginSession FoliaAppController::qrSessionSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return qrSession_;
}

AccountProfile FoliaAppController::activeOnlineAccount() const {
    return (activeOnlineSource_ == SourceId::QQ) ? qqSource_->getAccount() : neteaseSource_->getAccount();
}

AccountProfile FoliaAppController::neteaseAccount() const {
    return neteaseSource_->getAccount();
}

AccountProfile FoliaAppController::qqAccount() const {
    return qqSource_->getAccount();
}

AccountProfile FoliaAppController::navidromeAccount() const {
    return navidromeSource_->getAccount();
}

NavidromeConfig FoliaAppController::navidromeConfig() const {
    return navidromeSource_->config();
}

} // namespace folia::app
