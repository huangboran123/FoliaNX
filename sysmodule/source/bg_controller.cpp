#include "folia/sys/bg_controller.hpp"

#include "folia/color_extractor.hpp"
#include "folia/crypto_vault.hpp"
#include "folia/json_safe.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

#if defined(__SWITCH__)
#include <switch.h>
#endif

// Ultra-lean JPEG/PNG/BMP cover decoder for 48x48 overlay thumbnail + dynamic color extraction
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#include "stb_image.h"
#pragma GCC diagnostic pop

namespace folia::sys {
namespace {

using nlohmann::json;

constexpr const char* kVaultPath = "sdmc:/switch/FoliaNX/vault.fnx";
constexpr const char* kVaultLocalKey = "FoliaNX-Switch-Local-Session-Key-v1";
constexpr const char* kBgStatePath = "sdmc:/switch/FoliaNX/bg_state.json";
constexpr const char* kSysDiagPath = "sdmc:/switch/FoliaNX/sys_diag.log";
constexpr std::size_t kMaxCoverRawBytes = 192 * 1024;
constexpr std::size_t kMaxBgQueueTracks = 200;

void logCtrlDiag(const char* tag, const char* msg) {
    std::FILE* fp = std::fopen(kSysDiagPath, "ab");
    if (!fp) return;
    std::fseek(fp, 0, SEEK_END);
    if (std::ftell(fp) > 32768) {
        std::fclose(fp);
        fp = std::fopen(kSysDiagPath, "wb");
        if (!fp) return;
    }
    std::fprintf(fp, "[ctrl:%s] %s\n", tag ? tag : "?", msg ? msg : "unknown");
    std::fclose(fp);
}

// Zero-DOM JSON string escaper so saveBgState() & exportQueueJson() never allocate a huge DOM tree
void appendJsonString(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void appendTrackJsonCompact(std::string& out, const Track& t) {
    char numBuf[64];
    out += "{\"source\":";
    std::snprintf(numBuf, sizeof(numBuf), "%d", static_cast<int>(t.source));
    out += numBuf;
    out += ",\"id\":";         appendJsonString(out, t.id);
    out += ",\"title\":";      appendJsonString(out, t.title);
    out += ",\"artist\":";     appendJsonString(out, t.artist);
    out += ",\"album\":";      appendJsonString(out, t.album);
    out += ",\"coverUrl\":";   appendJsonString(out, t.coverUrl);
    out += ",\"localPath\":";  appendJsonString(out, t.localPath);
    out += ",\"extraMid\":";   appendJsonString(out, t.extraMid);
    out += ",\"mediaMid\":";   appendJsonString(out, t.mediaMid);
    out += ",\"durationSec\":";
    std::snprintf(numBuf, sizeof(numBuf), "%.2f", std::isfinite(t.durationSec) ? t.durationSec : 0.0);
    out += numBuf;
    out += ",\"playable\":";   out += (t.playable ? "true" : "false");
    out += ",\"isVip\":";      out += (t.isVip ? "true" : "false");
    out.push_back('}');
}

Track trackFromJson(const json& j) {
    Track t;
    t.source = static_cast<SourceId>(std::clamp(jsonInt(j, "source", 0), 0, 3));
    t.id = jsonStr(j, "id");
    t.title = jsonStr(j, "title");
    t.artist = jsonStr(j, "artist");
    t.album = jsonStr(j, "album");
    t.coverUrl = jsonStr(j, "coverUrl");
    t.localPath = jsonStr(j, "localPath");
    t.extraMid = jsonStr(j, "extraMid");
    t.mediaMid = jsonStr(j, "mediaMid");
    t.durationSec = jsonDouble(j, "durationSec", 0.0);
    t.playable = jsonBool(j, "playable", true);
    t.isVip = jsonBool(j, "isVip", false);
    return t;
}

std::string toLowerCopy(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::uint8_t floatToU8(float v) {
    return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(v * 255.0f)), 0, 255));
}

// Shrink remote cover URLs to small (~120..150px) thumbnails so download + decode stays < 100 KiB RAM!
std::string compactCoverUrl(std::string url) {
    auto replaceSubstr = [&](const char* from, const char* to) -> bool {
        const std::size_t pos = url.find(from);
        if (pos == std::string::npos) return false;
        url.replace(pos, std::strlen(from), to);
        return true;
    };

    if (url.find("music.126.net") != std::string::npos) {
        if (!replaceSubstr("param=500y500", "param=120y120") &&
            !replaceSubstr("param=400y400", "param=120y120") &&
            !replaceSubstr("param=300y300", "param=120y120")) {
            if (url.find('?') == std::string::npos) url += "?param=120y120";
        }
    } else if (url.find("gtimg.cn") != std::string::npos || url.find("y.qq.com") != std::string::npos) {
        replaceSubstr("T002R800x800", "T002R150x150") ||
        replaceSubstr("T002R500x500", "T002R150x150") ||
        replaceSubstr("T002R300x300", "T002R150x150");
    } else if (url.find("getCoverArt") != std::string::npos) {
        replaceSubstr("size=600", "size=128") ||
        replaceSubstr("size=500", "size=128") ||
        replaceSubstr("size=400", "size=128");
    }
    return url;
}

std::uint32_t readBe32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8)  |
           static_cast<std::uint32_t>(p[3]);
}

std::uint32_t readSynchsafe32(const std::uint8_t* p) {
    return ((static_cast<std::uint32_t>(p[0]) & 0x7Fu) << 21) |
           ((static_cast<std::uint32_t>(p[1]) & 0x7Fu) << 14) |
           ((static_cast<std::uint32_t>(p[2]) & 0x7Fu) << 7)  |
           (static_cast<std::uint32_t>(p[3]) & 0x7Fu);
}

bool looksLikeSupportedImage(const std::uint8_t* data, std::size_t len) {
    if (!data || len < 8) return false;
    // JPEG (FF D8 FF), PNG (89 50 4E 47), BMP (42 4D)
    if (data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return true;
    if (data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47) return true;
    if (data[0] == 0x42 && data[1] == 0x4D) return true;
    return false;
}

bool readFileCapped(const std::string& path, std::vector<std::uint8_t>& out, std::size_t maxBytes) {
    std::FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    out.resize(maxBytes);
    const std::size_t got = std::fread(out.data(), 1, maxBytes, fp);
    std::fclose(fp);
    out.resize(got);
    return got > 0;
}

// Extract embedded album art from local MP3 (ID3v2 APIC) or FLAC (METADATA_BLOCK_PICTURE),
// falling back to cover.jpg / cover.png / folder.jpg in the same directory.
bool loadLocalCoverBytes(const std::string& audioPath, std::vector<std::uint8_t>& outImg) {
    outImg.clear();
    if (audioPath.empty()) return false;

    std::vector<std::uint8_t> head;
    if (readFileCapped(audioPath, head, kMaxCoverRawBytes) && head.size() > 32) {
        // 1. ID3v2 APIC frame (MP3)
        if (head[0] == 'I' && head[1] == 'D' && head[2] == '3' && (head[3] == 3 || head[3] == 4)) {
            const std::uint8_t ver = head[3];
            const std::size_t tagLimit = std::min<std::size_t>(head.size(), 10u + readSynchsafe32(head.data() + 6));
            std::size_t pos = 10;
            // Skip optional extended header
            if ((head[5] & 0x40u) != 0 && pos + 4 <= tagLimit) {
                const std::uint32_t extSz = (ver == 4) ? readSynchsafe32(head.data() + pos) : (readBe32(head.data() + pos) + 4u);
                pos += extSz;
            }
            while (pos + 10 <= tagLimit) {
                if (head[pos] == 0) break;
                const std::uint32_t frameSz = (ver == 4) ? readSynchsafe32(head.data() + pos + 4) : readBe32(head.data() + pos + 4);
                if (frameSz == 0 || pos + 10 + frameSz > head.size()) break;
                if (std::memcmp(head.data() + pos, "APIC", 4) == 0 && frameSz > 16) {
                    const std::uint8_t* f = head.data() + pos + 10;
                    const std::size_t fEnd = frameSz;
                    const std::uint8_t enc = f[0];
                    std::size_t p = 1;
                    while (p < fEnd && f[p] != 0) ++p; // MIME
                    ++p; // skip MIME NUL
                    if (p < fEnd) ++p; // skip picture type byte
                    if (enc == 1 || enc == 2) {
                        while (p + 1 < fEnd && !(f[p] == 0 && f[p + 1] == 0)) p += 2;
                        p += 2;
                    } else {
                        while (p < fEnd && f[p] != 0) ++p;
                        ++p;
                    }
                    if (p < fEnd && looksLikeSupportedImage(f + p, fEnd - p)) {
                        outImg.assign(f + p, f + fEnd);
                        return true;
                    }
                }
                pos += 10 + frameSz;
            }
        }
        // 2. FLAC METADATA_BLOCK_PICTURE (type == 6)
        else if (head[0] == 'f' && head[1] == 'L' && head[2] == 'a' && head[3] == 'C') {
            std::size_t pos = 4;
            while (pos + 4 <= head.size()) {
                const bool isLast = (head[pos] & 0x80u) != 0;
                const std::uint8_t bType = head[pos] & 0x7Fu;
                const std::uint32_t bLen = (static_cast<std::uint32_t>(head[pos + 1]) << 16) |
                                           (static_cast<std::uint32_t>(head[pos + 2]) << 8)  |
                                           static_cast<std::uint32_t>(head[pos + 3]);
                pos += 4;
                if (pos + bLen > head.size()) break;
                if (bType == 6 && bLen > 32) {
                    const std::uint8_t* f = head.data() + pos;
                    std::size_t p = 4; // picture type
                    if (p + 4 <= bLen) {
                        const std::uint32_t mimeLen = readBe32(f + p);
                        p += 4 + mimeLen;
                    }
                    if (p + 4 <= bLen) {
                        const std::uint32_t descLen = readBe32(f + p);
                        p += 4 + descLen + 16; // w, h, depth, colors
                    }
                    if (p + 4 <= bLen) {
                        const std::uint32_t imgLen = readBe32(f + p);
                        p += 4;
                        if (imgLen > 0 && p + imgLen <= bLen && looksLikeSupportedImage(f + p, imgLen)) {
                            outImg.assign(f + p, f + p + imgLen);
                            return true;
                        }
                    }
                }
                pos += bLen;
                if (isLast) break;
            }
        }
    }

    // 3. Fallback: sibling cover image file in the track's folder
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(audioPath).parent_path();
    static constexpr const char* kCandidates[] = {
        "cover.jpg", "cover.png", "folder.jpg", "folder.png", "front.jpg", "album.jpg"
    };
    for (const char* name : kCandidates) {
        const std::filesystem::path cand = dir / name;
        if (std::filesystem::is_regular_file(cand, ec)) {
            const auto fsz = std::filesystem::file_size(cand, ec);
            if (!ec && fsz > 64 && fsz <= kMaxCoverRawBytes) {
                if (readFileCapped(cand.string(), outImg, static_cast<std::size_t>(fsz)) &&
                    looksLikeSupportedImage(outImg.data(), outImg.size())) {
                    return true;
                }
            }
        }
    }
    return false;
}

// Center-crop and box-filter downscale RGB888 source image into exact kBgCoverDim x kBgCoverDim RGBA8888.
void downscaleCenterCropRgb(
    const std::uint8_t* src,
    int srcW,
    int srcH,
    std::vector<std::uint8_t>& dstOut) {
    dstOut.assign(kBgCoverBytes, 0);
    if (!src || srcW <= 0 || srcH <= 0) return;

    const int side = std::min(srcW, srcH);
    const int cropX = (srcW - side) / 2;
    const int cropY = (srcH - side) / 2;
    const int dim = static_cast<int>(kBgCoverDim);

    for (int ty = 0; ty < dim; ++ty) {
        const int y0 = cropY + (ty * side) / dim;
        const int y1 = std::max(y0 + 1, cropY + ((ty + 1) * side) / dim);
        for (int tx = 0; tx < dim; ++tx) {
            const int x0 = cropX + (tx * side) / dim;
            const int x1 = std::max(x0 + 1, cropX + ((tx + 1) * side) / dim);

            std::uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int y = y0; y < y1 && y < srcH; ++y) {
                const std::uint8_t* row = src + (static_cast<std::size_t>(y) * static_cast<std::size_t>(srcW)) * 3;
                for (int x = x0; x < x1 && x < srcW; ++x) {
                    sr += row[x * 3 + 0];
                    sg += row[x * 3 + 1];
                    sb += row[x * 3 + 2];
                    ++cnt;
                }
            }
            const std::size_t di = (static_cast<std::size_t>(ty) * kBgCoverDim + static_cast<std::size_t>(tx)) * 4;
            if (cnt > 0) {
                dstOut[di + 0] = static_cast<std::uint8_t>(sr / cnt);
                dstOut[di + 1] = static_cast<std::uint8_t>(sg / cnt);
                dstOut[di + 2] = static_cast<std::uint8_t>(sb / cnt);
                dstOut[di + 3] = 255;
            }
        }
    }
}

} // namespace

BgServiceController::BgServiceController()
    : http_(createSwitchNativeHttpClient())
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
}

BgServiceController::~BgServiceController() {
    shutdown();
}

#if defined(__SWITCH__)
void* BgServiceController::workerEntry(void* arg) {
    // Low priority (52) ensures cover downloads, API requests, SD saves & game volume IPC
    // NEVER preempt the real-time audio decode/output thread (prio 32).
    svcSetThreadPriority(CUR_THREAD_HANDLE, 52);
    try {
        static_cast<BgServiceController*>(arg)->workerLoop();
    } catch (const std::exception& e) {
        logCtrlDiag("worker_top", e.what());
    } catch (...) {
        logCtrlDiag("worker_top", "unknown exception");
    }
    return nullptr;
}
#endif

void BgServiceController::workerLoop() {
    auto lastGamePoll = std::chrono::steady_clock::now() - std::chrono::seconds(3);
    auto lastSessionKeepAlive = std::chrono::steady_clock::now();

    for (;;) {
        std::function<void()> task;
        bool doGameVolPoll = false;
        bool doSessionKeepAlive = false;
        {
            std::unique_lock<std::mutex> lock(workerMutex_);
            workerCv_.wait_for(lock, std::chrono::milliseconds(2500), [this]() {
                return stopping_.load(std::memory_order_acquire) ||
                       !workerQueue_.empty() ||
                       gameVolWake_.load(std::memory_order_acquire) ||
                       vaultCookieSaveDirty_.load(std::memory_order_acquire);
            });
            if (stopping_.load(std::memory_order_acquire) && workerQueue_.empty()) break;

            if (!workerQueue_.empty()) {
                task = std::move(workerQueue_.front());
                workerQueue_.pop_front();
            }
            const auto now = std::chrono::steady_clock::now();
            if (gameVolWake_.exchange(false, std::memory_order_acq_rel) ||
                std::chrono::duration_cast<std::chrono::milliseconds>(now - lastGamePoll).count() >= 2500) {
                lastGamePoll = now;
                doGameVolPoll = true;
            }
            if (std::chrono::duration_cast<std::chrono::seconds>(now - lastSessionKeepAlive).count() >= 2700) {
                lastSessionKeepAlive = now;
                doSessionKeepAlive = true;
            }
        }

        if (doGameVolPoll && !stopping_.load(std::memory_order_acquire)) {
            try {
                audio_.pollGameVolume(true);
                if (stateSaveDirty_.exchange(false, std::memory_order_acq_rel)) {
                    saveBgState();
                }
                if (vaultCookieSaveDirty_.exchange(false, std::memory_order_acq_rel)) {
                    saveRefreshedCookiesToVault();
                }
            } catch (const std::exception& e) {
                logCtrlDiag("poll_save", e.what());
            } catch (...) {
                logCtrlDiag("poll_save", "unknown exception");
            }
        }
        if (doSessionKeepAlive && !stopping_.load(std::memory_order_acquire)) {
            try {
                if (neteaseSource_) neteaseSource_->ensureSessionFresh(false);
                if (qqSource_) qqSource_->ensureSessionFresh(false);
                if (vaultCookieSaveDirty_.exchange(false, std::memory_order_acq_rel)) {
                    saveRefreshedCookiesToVault();
                }
            } catch (const std::exception& e) {
                logCtrlDiag("keepalive", e.what());
            } catch (...) {
                logCtrlDiag("keepalive", "unknown exception");
            }
        }
        if (task) {
            try {
                task();
            } catch (const std::exception& e) {
                logCtrlDiag("task", e.what());
            } catch (...) {
                logCtrlDiag("task", "unknown exception");
            }
        }
    }
}

void BgServiceController::postWork(std::function<void()> task, bool clearPending) {
    {
        std::lock_guard<std::mutex> lock(workerMutex_);
        if (!workerStarted_ || stopping_.load(std::memory_order_acquire)) return;
        if (clearPending) workerQueue_.clear();
        workerQueue_.push_back(std::move(task));
    }
    workerCv_.notify_one();
}

bool BgServiceController::init() {
    stopping_.store(false, std::memory_order_release);
    std::error_code ec;
    std::filesystem::create_directories("sdmc:/switch/FoliaNX", ec);

#if defined(__SWITCH__)
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 96 * 1024);
    workerStarted_ = (pthread_create(&workerThread_, &attr, &BgServiceController::workerEntry, this) == 0);
    pthread_attr_destroy(&attr);
#else
    workerThread_ = std::thread(&BgServiceController::workerLoop, this);
    workerStarted_ = true;
#endif

    cache_.init("sdmc:/switch/FoliaNX/cache");

    // Persist silently rotated NetEase/QQ tokens back to vault.fnx across Switch sleep/wake cycles
    auto markCookiesDirty = [this]() {
        vaultCookieSaveDirty_.store(true, std::memory_order_release);
        workerCv_.notify_one();
    };
    neteaseSource_->setOnCredentialUpdated(markCookiesDirty);
    qqSource_->setOnCredentialUpdated(markCookiesDirty);

    audio_.setOnTrackEnded([this]() {
        BgLoopMode mode;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            mode = loopMode_;
        }
        if (mode == BgLoopMode::One) {
            int idx = -1;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                idx = queueIndex_;
            }
            if (idx >= 0) playIndex(static_cast<std::uint32_t>(idx));
        } else {
            nextTrack();
        }
    });
    audio_.setOnStreamNeedRecover([this](double resumePosSec, bool urlExpired) {
        recoverCurrentTrackAt(resumePosSec, urlExpired, false);
    });
    audio_.init();

    // Restore persisted background settings/queue & asynchronously load vault credentials
    loadBgState();
    reloadVaultAsync();
    return true;
}

void BgServiceController::shutdown() {
    playGen_.fetch_add(1, std::memory_order_acq_rel);
    stopping_.store(true, std::memory_order_release);
    workerCv_.notify_all();
#if defined(__SWITCH__)
    if (workerStarted_) {
        pthread_join(workerThread_, nullptr);
        workerStarted_ = false;
    }
#else
    if (workerStarted_ && workerThread_.joinable()) {
        workerThread_.join();
        workerStarted_ = false;
    }
#endif
    audio_.shutdown();
    saveBgState();
    if (http_) http_->shutdownNetwork();
}

void BgServiceController::loadVaultLockedOrAsync() {
    auto plain = CredentialVault::loadEncryptedFile(kVaultPath, kVaultLocalKey);
    if (!plain) return;
    auto j = json::parse(*plain, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;

    std::string ncmCookie = jsonStr(j, "netease_cookie");
    if (!ncmCookie.empty()) {
        neteaseSource_->setAuthCookie(ncmCookie);
    }
    std::string qqCookie = jsonStr(j, "qq_cookie");
    if (!qqCookie.empty()) {
        qqSource_->setAuthCookie(qqCookie);
    }
    NavidromeConfig navCfg;
    navCfg.serverUrl = jsonStr(j, "navidrome_url");
    navCfg.username = jsonStr(j, "navidrome_user");
    navCfg.password = jsonStr(j, "navidrome_pass");
    if (!navCfg.serverUrl.empty() && !navCfg.username.empty() && !navCfg.password.empty()) {
        navidromeSource_->configure(navCfg);
    }

    std::lock_guard<std::mutex> lock(stateMutex_);
    preferredQuality_ = static_cast<AudioQuality>(std::clamp(jsonInt(j, "quality", 2), 0, 4));
    lyricOffsetMs_ = jsonInt(j, "lyric_offset_ms", 0);
}

void BgServiceController::saveRefreshedCookiesToVault() {
    auto plain = CredentialVault::loadEncryptedFile(kVaultPath, kVaultLocalKey);
    if (!plain) return;
    auto j = json::parse(*plain, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;

    bool changed = false;
    if (neteaseSource_) {
        const std::string nc = neteaseSource_->getAuthCookie();
        if (!nc.empty() && jsonStr(j, "netease_cookie") != nc) {
            j["netease_cookie"] = nc;
            changed = true;
        }
    }
    if (qqSource_) {
        const std::string qc = qqSource_->getAuthCookie();
        if (!qc.empty() && jsonStr(j, "qq_cookie") != qc) {
            j["qq_cookie"] = qc;
            changed = true;
        }
    }
    if (changed) {
        CredentialVault::saveEncryptedFile(kVaultPath, j.dump(), kVaultLocalKey);
    }
}

void BgServiceController::reloadVaultAsync() {
    postWork([this]() { loadVaultLockedOrAsync(); }, false);
}

void BgServiceController::loadBgState() {
    try {
        std::FILE* fp = std::fopen(kBgStatePath, "rb");
        if (!fp) return;
        std::fseek(fp, 0, SEEK_END);
        const long sz = std::ftell(fp);
        std::fseek(fp, 0, SEEK_SET);
        if (sz <= 0 || sz > 384 * 1024) {
            std::fclose(fp);
            return;
        }
        std::string raw(static_cast<std::size_t>(sz), '\0');
        const std::size_t got = std::fread(raw.data(), 1, raw.size(), fp);
        std::fclose(fp);
        raw.resize(got);

        auto j = json::parse(raw, nullptr, false);
        std::string().swap(raw); // Free raw buffer immediately before constructing Track objects
        if (j.is_discarded() || !j.is_object()) return;

        const float mv = static_cast<float>(std::clamp(jsonDouble(j, "music_volume", 0.85), 0.0, 1.0));
        const float gv = static_cast<float>(std::clamp(jsonDouble(j, "game_volume", 1.0), 0.0, 1.0));
        audio_.setMusicVolume(mv);
        audio_.setGameVolume(gv);

        const int savedCacheLimit = jsonInt(j, "cache_limit_mb", 512);
        const std::uint32_t clampedLimit = static_cast<std::uint32_t>(std::max(0, savedCacheLimit));
        desiredCacheLimitMb_.store(clampedLimit, std::memory_order_release);
        cache_.setLimitMb(clampedLimit);

        std::lock_guard<std::mutex> lock(stateMutex_);
        loopMode_ = static_cast<BgLoopMode>(std::clamp(jsonInt(j, "loop_mode", 0), 0, 2));

        if (const json* qArr = jsonArr(j, "queue")) {
            queue_.clear();
            queue_.reserve(std::min<std::size_t>(qArr->size(), kMaxBgQueueTracks));
            for (const auto& item : *qArr) {
                if (queue_.size() >= kMaxBgQueueTracks) break;
                Track t = trackFromJson(item);
                if (!t.id.empty() || !t.localPath.empty()) {
                    queue_.push_back(std::move(t));
                }
            }
            int savedIdx = jsonInt(j, "queue_index", 0);
            if (!queue_.empty()) {
                queueIndex_ = std::clamp(savedIdx, 0, static_cast<int>(queue_.size()) - 1);
                statusMessage_ = "已恢复上次队列（按播放继续）";
            }
            ++queueRevision_;
        }
    } catch (const std::exception& e) {
        logCtrlDiag("load_state", e.what());
    } catch (...) {
        logCtrlDiag("load_state", "unknown exception");
    }
}

void BgServiceController::saveBgState() {
    try {
        std::error_code ec;
        std::filesystem::create_directories("sdmc:/switch/FoliaNX", ec);
        std::ofstream ofs(kBgStatePath, std::ios::binary | std::ios::trunc);
        if (!ofs) return;

        // Stream JSON directly track-by-track (< 2 KiB peak RAM instead of ~1 MiB nlohmann DOM!)
        float mv = audio_.musicVolume();
        float gv = audio_.gameVolume();
        int loopM = 0;
        int qIdx = -1;
        std::size_t qCount = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            loopM = static_cast<int>(loopMode_);
            qIdx = queueIndex_;
            qCount = std::min<std::size_t>(queue_.size(), kMaxBgQueueTracks);
        }

        const std::uint32_t cacheLim = cache_.limitMb();
        char hdr[200];
        std::snprintf(hdr, sizeof(hdr),
                      "{\"music_volume\":%.3f,\"game_volume\":%.3f,\"loop_mode\":%d,\"cache_limit_mb\":%u,\"queue_index\":%d,\"queue\":[",
                      mv, gv, loopM, cacheLim, qIdx);
        ofs << hdr;

        std::string itemBuf;
        itemBuf.reserve(1024);
        for (std::size_t i = 0; i < qCount; ++i) {
            Track t;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                if (i >= queue_.size()) break;
                t = queue_[i];
            }
            itemBuf.clear();
            if (i > 0) itemBuf.push_back(',');
            appendTrackJsonCompact(itemBuf, t);
            ofs.write(itemBuf.data(), static_cast<std::streamsize>(itemBuf.size()));
        }
        ofs << "]}";
    } catch (const std::exception& e) {
        logCtrlDiag("save_state", e.what());
    } catch (...) {
        logCtrlDiag("save_state", "unknown exception");
    }
}

bool BgServiceController::setQueueFromJson(
    std::string jsonUtf8,
    std::uint32_t startIndex,
    bool autoPlay,
    double startPositionSec,
    std::uint32_t* outQueueRev) {
    try {
        auto j = json::parse(jsonUtf8, nullptr, false);
        std::string().swap(jsonUtf8); // Immediately release raw IPC payload before building queue
        const json* arr = j.is_array() ? &j : jsonArr(j, "tracks");
        if (!arr || arr->empty()) return false;

        std::vector<Track> parsed;
        parsed.reserve(std::min<std::size_t>(arr->size(), kMaxBgQueueTracks));
        for (const auto& item : *arr) {
            if (parsed.size() >= kMaxBgQueueTracks) break;
            Track t = trackFromJson(item);
            if (!t.id.empty() || !t.localPath.empty()) {
                parsed.push_back(std::move(t));
            }
        }
        j = json(); // Immediately free parsed DOM tree
        if (parsed.empty()) return false;

        const int idx = std::clamp(static_cast<int>(startIndex), 0, static_cast<int>(parsed.size()) - 1);
        const double clampedPos = std::max(0.0, startPositionSec);
        Track target;
        std::uint64_t gen = 0;
        std::uint32_t newRev = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            queue_ = std::move(parsed);
            queueIndex_ = idx;
            newRev = ++queueRevision_;
            target = queue_[idx];
            hasCoverArt_ = false;
            coverRgba_.clear();
            coverRgba_.shrink_to_fit();
            ++coverRevision_;
            statusMessage_ = autoPlay ? ("正在加载: " + target.title) : "队列已同步";
            recoverAttempts_ = 0;
            lastResumePosSec_ = clampedPos;
            gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
        }
        if (outQueueRev) *outQueueRev = newRev;

        if (!autoPlay) {
            audio_.stop();
        }

        postWork([this, target, gen, autoPlay, clampedPos]() {
            saveBgState();
            if (autoPlay) {
                resolveAndStartTrack(target, gen, clampedPos);
            } else {
                fetchCoverAndExtractColor(target, gen);
            }
        }, true);
        return true;
    } catch (const std::exception& e) {
        logCtrlDiag("set_queue", e.what());
        return false;
    } catch (...) {
        logCtrlDiag("set_queue", "unknown exception");
        return false;
    }
}

std::string BgServiceController::exportQueueJson() const {
    try {
        std::string out;
        out.reserve(16 * 1024);
        out.push_back('[');
        std::size_t count = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            count = std::min<std::size_t>(queue_.size(), kMaxBgQueueTracks);
        }
        constexpr std::size_t kMaxExportBytes = 240 * 1024;
        std::string itemBuf;
        itemBuf.reserve(1024);
        for (std::size_t i = 0; i < count; ++i) {
            Track t;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                if (i >= queue_.size()) break;
                t = queue_[i];
            }
            itemBuf.clear();
            if (i > 0) itemBuf.push_back(',');
            appendTrackJsonCompact(itemBuf, t);
            if (out.size() + itemBuf.size() + 2 > kMaxExportBytes) break;
            out += itemBuf;
        }
        out.push_back(']');
        return out;
    } catch (const std::exception& e) {
        logCtrlDiag("export_queue", e.what());
        return "[]";
    } catch (...) {
        logCtrlDiag("export_queue", "unknown exception");
        return "[]";
    }
}

void BgServiceController::fetchCoverAndExtractColor(const Track& track, std::uint64_t gen) {
    if (playGen_.load(std::memory_order_acquire) != gen || stopping_.load(std::memory_order_acquire)) {
        return;
    }

    std::vector<std::uint8_t> rawImg;
    if (!track.coverUrl.empty() &&
        (track.coverUrl.rfind("http://", 0) == 0 || track.coverUrl.rfind("https://", 0) == 0)) {
        HttpRequest req;
        req.method = "GET";
        req.url = compactCoverUrl(track.coverUrl);
        req.timeoutMs = 8000;
        rawImg.reserve(32 * 1024);
        auto resp = http_->streamGet(req, [&](const std::uint8_t* data, std::size_t sz) -> bool {
            if (playGen_.load(std::memory_order_acquire) != gen || stopping_.load(std::memory_order_acquire)) {
                return false;
            }
            if (rawImg.size() + sz > kMaxCoverRawBytes) {
                rawImg.clear();
                return false;
            }
            rawImg.insert(rawImg.end(), data, data + sz);
            return true;
        });
        if (resp.statusCode < 200 || resp.statusCode >= 300 || !looksLikeSupportedImage(rawImg.data(), rawImg.size())) {
            rawImg.clear();
        }
    } else if (!track.localPath.empty()) {
        loadLocalCoverBytes(track.localPath, rawImg);
    }

    if (rawImg.empty() || playGen_.load(std::memory_order_acquire) != gen || stopping_.load(std::memory_order_acquire)) {
        return;
    }

    // Strictly cap decoded cover pixel buffer (<= 360x360x3 = 388 KiB) to stay safe inside 3.0 MiB heap
    int imgW = 0, imgH = 0, imgComp = 0;
    if (!stbi_info_from_memory(rawImg.data(), static_cast<int>(rawImg.size()), &imgW, &imgH, &imgComp)) {
        return;
    }
    if (imgW <= 0 || imgH <= 0 || imgW > 512 || imgH > 512 ||
        static_cast<std::size_t>(imgW) * static_cast<std::size_t>(imgH) > 360u * 360u) {
        return;
    }

    int decW = 0, decH = 0, decComp = 0;
    stbi_uc* pixels = stbi_load_from_memory(
        rawImg.data(), static_cast<int>(rawImg.size()), &decW, &decH, &decComp, 3);
    rawImg.clear();
    rawImg.shrink_to_fit();
    if (!pixels) return;

    std::vector<std::uint8_t> thumb;
    downscaleCenterCropRgb(pixels, decW, decH, thumb);
    stbi_image_free(pixels);

    if (playGen_.load(std::memory_order_acquire) != gen || stopping_.load(std::memory_order_acquire)) {
        return;
    }

    // Extract vibrant cover-driven theme colors for FoliaNX.ovl progress bar & play/pause button
    const ThemePalette pal = ColorExtractor::extractFromPixels(
        thumb.data(), static_cast<int>(kBgCoverDim), static_cast<int>(kBgCoverDim), 4, false);

    std::lock_guard<std::mutex> lock(stateMutex_);
    if (playGen_.load(std::memory_order_acquire) != gen) return;
    coverRgba_ = std::move(thumb);
    hasCoverArt_ = (coverRgba_.size() == kBgCoverBytes);
    accentR_ = floatToU8(pal.accent.r);
    accentG_ = floatToU8(pal.accent.g);
    accentB_ = floatToU8(pal.accent.b);
    accentSubR_ = floatToU8(pal.orbHighlight.r);
    accentSubG_ = floatToU8(pal.orbHighlight.g);
    accentSubB_ = floatToU8(pal.orbHighlight.b);
    ++coverRevision_;
}

void BgServiceController::resolveAndStartTrack(
    const Track& track,
    std::uint64_t gen,
    double startPosSec,
    bool isRecovery,
    bool urlExpired) {
    if (playGen_.load(std::memory_order_acquire) != gen || stopping_.load(std::memory_order_acquire)) {
        return;
    }

    AudioQuality pref;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        pref = preferredQuality_;
        statusMessage_ = std::string(sourceDisplayName(track.source)) +
                         (isRecovery ? (urlExpired ? " · 正在刷新直链..." : " · 正在重连续播...")
                                     : " · 正在解析音源...");
    }

    // Check shared disk audio cache first for online tracks (zero network latency on cache hit, even on recovery!)
    std::string cacheKey;
    if (track.source != SourceId::Local) {
        cacheKey = AudioCacheManager::makeKey(track.source, track.id, pref);
        cache_.setActiveKey(cacheKey);
        if (auto cachedPath = cache_.lookupAndTouch(cacheKey)) {
            if (playGen_.load(std::memory_order_acquire) != gen) return;
            StreamInfo cachedStream;
            cachedStream.url = *cachedPath;
            cachedStream.actualQuality = pref;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                currentStream_ = cachedStream;
                statusMessage_ = std::string(sourceDisplayName(track.source)) + " · 缓存直播";
            }
            BgStreamCacheOptions cacheOpt;
            cacheOpt.isCachedLocal = true;
            audio_.playStream(cachedStream, track.durationSec, startPosSec, cacheOpt);
            fetchCoverAndExtractColor(track, gen);
            return;
        }
        // Only show RefreshingUrl ("直链已过期 · 刷新续播中") when HTTP 401/403/410 actually occurred!
        audio_.setNetState(isRecovery
            ? (urlExpired ? BgNetState::RefreshingUrl : BgNetState::Reconnecting)
            : BgNetState::ResolvingUrl);

        // Refresh vault lazily only if online source hasn't loaded credentials yet
        auto src = registry_.get(track.source);
        if (src && src->getAuthCookie().empty()) {
            loadVaultLockedOrAsync();
        }
    } else {
        cache_.setActiveKey({});
    }

    auto src = registry_.get(track.source);
    if (!src) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusMessage_ = "未找到对应音源模块";
        audio_.markErrorWithKind(statusMessage_, BgErrorKind::NotFound);
        return;
    }

    StreamInfo stream = src->resolveStream(track, pref);
    if (playGen_.load(std::memory_order_acquire) != gen) return;

    // Background engine now decodes AAC/ADTS, M4A (AAC/ALAC), Opus and Ogg Vorbis natively,
    // so no format-downgrade workaround is needed for Navidrome M4A/OPUS streams.

    if (stream.url.empty()) {
        const std::string err = stream.error.empty() ? "未能解析可用音频流" : stream.error;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusMessage_ = err;
        }
        audio_.markErrorWithKind(err, bgClassifyErrorText(err));
        return;
    }

    {
        const AccountProfile acc = src->getAccount();
        std::lock_guard<std::mutex> lock(stateMutex_);
        currentStream_ = stream;
        if (stream.isTrial) {
            statusMessage_ = acc.authExpired
                ? (std::string(sourceDisplayName(track.source)) + " · 登录已过期，仅试听（请重新扫码）")
                : (std::string(sourceDisplayName(track.source)) + " · 试听片段（需 VIP 会员）");
        } else {
            statusMessage_ = std::string(sourceDisplayName(track.source)) + " · " + audioQualityLabel(stream.actualQuality);
        }
    }

    BgStreamCacheOptions cacheOpt;
    if (track.source != SourceId::Local && !cacheKey.empty() &&
        !stream.isTrial && cache_.limitMb() > 0) {
        cacheOpt.cache = &cache_;
        cacheOpt.cacheKey = cacheKey;
    }
    audio_.playStream(stream, track.durationSec, startPosSec, std::move(cacheOpt));

    // Fetch small album art thumbnail + extract cover theme colors for the Tesla overlay
    fetchCoverAndExtractColor(track, gen);
}

void BgServiceController::recoverCurrentTrackAt(double resumePosSec, bool urlExpired, bool manualTrigger) {
    Track cur;
    std::uint64_t gen = 0;
    double safePos = std::max(0.0, resumePosSec);
    int attemptNum = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (queue_.empty() || queueIndex_ < 0 || queueIndex_ >= static_cast<int>(queue_.size())) {
            return;
        }
        // Reset retry counter if track played smoothly for >= 8s since last recovery
        if (manualTrigger || audio_.healthyPlayMs() >= 8000u) {
            recoverAttempts_ = 0;
        }
        if (!manualTrigger) {
            if (recoverAttempts_ >= 3) {
                if (safePos > 0.5) lastResumePosSec_ = safePos;
                statusMessage_ = urlExpired ? "直链已过期 · 按播放键重新获取"
                                            : "网络异常 · 按播放键重试";
                audio_.setNetState(urlExpired ? BgNetState::NetError : BgNetState::NetError);
                if (urlExpired) audio_.setErrorKind(BgErrorKind::UrlExpired);
                return;
            }
            ++recoverAttempts_;
        }
        attemptNum = recoverAttempts_;
        if (safePos > 0.5) {
            lastResumePosSec_ = safePos;
        } else if (lastResumePosSec_ > 0.5) {
            safePos = lastResumePosSec_;
        }
        cur = queue_[queueIndex_];
        statusMessage_ = urlExpired ? "直链已过期，正在刷新续播..." : "正在重连续播...";
        gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }

    audio_.setNetState(urlExpired ? BgNetState::RefreshingUrl : BgNetState::Reconnecting);
    postWork([this, cur, gen, safePos, urlExpired, manualTrigger, attemptNum]() {
        if (!manualTrigger) {
            const int waitSteps = std::clamp(attemptNum * 8, 8, 24);
            for (int i = 0; i < waitSteps; ++i) {
                if (stopping_.load(std::memory_order_acquire) ||
                    playGen_.load(std::memory_order_acquire) != gen) {
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        resolveAndStartTrack(cur, gen, safePos, true, urlExpired);
    }, true);
}

void BgServiceController::playPause() {
    const BgPlayState st = audio_.state();
    const BgNetState ns = audio_.netState();
    auto bestResumePos = [this]() -> double {
        double p = audio_.currentTimeSec();
        if (p > 0.5) return p;
        std::lock_guard<std::mutex> lock(stateMutex_);
        return lastResumePosSec_;
    };
    if (st == BgPlayState::Playing) {
        audio_.setPaused(true);
        return;
    }
    if (st == BgPlayState::Paused) {
        if (ns == BgNetState::NetError || ns == BgNetState::StreamError) {
            recoverCurrentTrackAt(bestResumePos(), audio_.errorKind() == BgErrorKind::UrlExpired, true);
        } else {
            audio_.setPaused(false);
        }
        return;
    }
    if (st == BgPlayState::Error || ns == BgNetState::NetError || ns == BgNetState::StreamError) {
        // Manual retry (A / overlay play). Preserve the URL-expired flag so re-resolving the
        // stream is reflected in UI status instead of being lost as plain "reconnecting".
        recoverCurrentTrackAt(bestResumePos(), audio_.errorKind() == BgErrorKind::UrlExpired, true);
        return;
    }
    // If Idle with a restored queue, start playing current index automatically!
    int idx = -1;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (!queue_.empty()) {
            idx = std::clamp(queueIndex_, 0, static_cast<int>(queue_.size()) - 1);
        }
    }
    if (idx >= 0) {
        playIndex(static_cast<std::uint32_t>(idx));
    } else {
        loadLocalLibraryAndPlayAsync();
    }
}

void BgServiceController::setPaused(bool paused) {
    if (!paused) {
        const BgPlayState st = audio_.state();
        const BgNetState ns = audio_.netState();
        if (st == BgPlayState::Error || ns == BgNetState::NetError || ns == BgNetState::StreamError) {
            double p = audio_.currentTimeSec();
            if (p <= 0.5) {
                std::lock_guard<std::mutex> lock(stateMutex_);
                p = lastResumePosSec_;
            }
            recoverCurrentTrackAt(p, audio_.errorKind() == BgErrorKind::UrlExpired, true);
            return;
        }
    }
    audio_.setPaused(paused);
}

void BgServiceController::stop() {
    playGen_.fetch_add(1, std::memory_order_acq_rel);
    audio_.stop();
    std::lock_guard<std::mutex> lock(stateMutex_);
    lastResumePosSec_ = 0.0;
    statusMessage_ = "已停止";
}

void BgServiceController::nextTrack() {
    Track next;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (queue_.empty()) return;
        if (loopMode_ == BgLoopMode::Shuffle && queue_.size() > 1) {
            static thread_local std::mt19937 rng(std::random_device{}());
            std::uniform_int_distribution<int> dist(0, static_cast<int>(queue_.size()) - 1);
            int pick = dist(rng);
            if (pick == queueIndex_) pick = (pick + 1) % static_cast<int>(queue_.size());
            queueIndex_ = pick;
        } else {
            queueIndex_ = (queueIndex_ + 1) % static_cast<int>(queue_.size());
        }
        ++queueRevision_;
        next = queue_[queueIndex_];
        hasCoverArt_ = false;
        coverRgba_.clear();
        ++coverRevision_;
        statusMessage_ = "正在切歌: " + next.title;
        recoverAttempts_ = 0;
        lastResumePosSec_ = 0.0;
        gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    postWork([this, next, gen]() {
        saveBgState();
        resolveAndStartTrack(next, gen);
    }, true);
}

void BgServiceController::prevTrack() {
    Track prev;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (queue_.empty()) return;
        queueIndex_ = (queueIndex_ - 1 + static_cast<int>(queue_.size())) % static_cast<int>(queue_.size());
        ++queueRevision_;
        prev = queue_[queueIndex_];
        hasCoverArt_ = false;
        coverRgba_.clear();
        ++coverRevision_;
        statusMessage_ = "正在切歌: " + prev.title;
        recoverAttempts_ = 0;
        lastResumePosSec_ = 0.0;
        gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    postWork([this, prev, gen]() {
        saveBgState();
        resolveAndStartTrack(prev, gen);
    }, true);
}

void BgServiceController::playIndex(std::uint32_t index) {
    Track target;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (queue_.empty()) return;
        queueIndex_ = std::clamp(static_cast<int>(index), 0, static_cast<int>(queue_.size()) - 1);
        ++queueRevision_;
        target = queue_[queueIndex_];
        hasCoverArt_ = false;
        coverRgba_.clear();
        ++coverRevision_;
        statusMessage_ = "正在加载: " + target.title;
        recoverAttempts_ = 0;
        lastResumePosSec_ = 0.0;
        gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    postWork([this, target, gen]() {
        saveBgState();
        resolveAndStartTrack(target, gen);
    }, true);
}

void BgServiceController::seekSeconds(double targetSec) {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastResumePosSec_ = std::max(0.0, targetSec);
    }
    audio_.seekTo(targetSec);
}

void BgServiceController::setMusicVolume(float vol) {
    audio_.setMusicVolume(vol);
    stateSaveDirty_.store(true, std::memory_order_release);
}

void BgServiceController::setGameVolume(float vol) {
    audio_.setGameVolume(vol);
    stateSaveDirty_.store(true, std::memory_order_release);
    gameVolWake_.store(true, std::memory_order_release);
    workerCv_.notify_one();
}

void BgServiceController::setLoopMode(BgLoopMode mode) {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        loopMode_ = mode;
    }
    postWork([this]() { saveBgState(); }, false);
}

void BgServiceController::setLyricPosition(BgLyricPosition /*pos*/) {
    // Floating lyrics disabled to preserve emuMMC VI stability
}

void BgServiceController::setAudioQuality(AudioQuality q) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    preferredQuality_ = q;
}

void BgServiceController::setLyricOffsetMs(std::int32_t offsetMs) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    lyricOffsetMs_ = std::clamp(offsetMs, -5000, 5000);
}

void BgServiceController::setCacheLimitMb(std::uint32_t limitMb) {
    desiredCacheLimitMb_.store(limitMb, std::memory_order_release);
    postWork([this, limitMb]() {
        cache_.setLimitMb(limitMb);
        saveBgState();
    }, false);
}

void BgServiceController::clearAudioCache() {
    postWork([this]() {
        cache_.clearAll();
    }, false);
}

void BgServiceController::loadLocalLibraryAndPlayAsync() {
    postWork([this]() {
        localSource_->rescan();
        auto tracks = localSource_->libraryTracks();
        if (tracks.empty()) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusMessage_ = "sdmc:/music 中未找到本地音频";
            return;
        }
        Track first;
        std::uint64_t gen = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            queue_ = std::move(tracks);
            queueIndex_ = 0;
            ++queueRevision_;
            first = queue_[0];
            hasCoverArt_ = false;
            coverRgba_.clear();
            ++coverRevision_;
            recoverAttempts_ = 0;
            lastResumePosSec_ = 0.0;
            gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
        }
        saveBgState();
        resolveAndStartTrack(first, gen);
    }, true);
}

bool BgServiceController::copyCoverArt(std::uint8_t* dstRgba, std::size_t dstSize, std::uint32_t& outRev) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    outRev = coverRevision_;
    if (!hasCoverArt_ || coverRgba_.size() != kBgCoverBytes || !dstRgba || dstSize < kBgCoverBytes) {
        return false;
    }
    std::memcpy(dstRgba, coverRgba_.data(), kBgCoverBytes);
    return true;
}

void BgServiceController::fillStatus(BgStatus& out) const {
    out = BgStatus{};
    out.version = kBgIpcVersion;
    out.playState = static_cast<std::uint8_t>(audio_.state());
    out.positionSec = audio_.currentTimeSec();
    out.durationSec = audio_.durationSec();
    out.musicVolume = audio_.musicVolume();
    out.gameVolume = audio_.gameVolume();
    out.gameAudioAvailable = audio_.isGameAudioAvailable() ? 1u : 0u;
    out.netState = static_cast<std::uint8_t>(audio_.netState());
    out.errorKind = static_cast<std::uint8_t>(audio_.errorKind());
    out.bufferPercent = audio_.bufferPercent();
    out.retryCount = audio_.retryCount();
    out.netSpeedKBps = audio_.netSpeedKBps();

    const AudioCacheStats cstats = cache_.stats();
    out.cacheLimitMb = desiredCacheLimitMb_.load(std::memory_order_acquire);
    std::uint32_t usedMb = static_cast<std::uint32_t>((cstats.usedBytes + (512u * 1024u)) / (1024u * 1024u));
    if (usedMb == 0 && cstats.usedBytes > 0) usedMb = 1;
    out.cacheUsedMb = usedMb;
    out.cacheTrackCount = cstats.trackCount;

    const AudioBands bands = audio_.latestBands();
    out.bassEnergy = bands.bass;
    out.midEnergy = bands.mid;
    out.highEnergy = bands.treble;
    out.rmsEnergy = bands.peakPower;
    out.kickEnergy = bands.kickEnergy;
    out.snareEnergy = bands.snareEnergy;
    out.hihatEnergy = bands.hihatEnergy;
    out.beatImpact = bands.beatImpact;
    out.downbeatImpact = bands.downbeatImpact;
    out.beatCount = bands.beatCount;

    std::lock_guard<std::mutex> lock(stateMutex_);
    out.queueRevision = queueRevision_;
    out.coverRevision = coverRevision_;
    out.hasCoverArt = hasCoverArt_ ? 1u : 0u;
    out.accentR = accentR_;
    out.accentG = accentG_;
    out.accentB = accentB_;
    out.accentSubR = accentSubR_;
    out.accentSubG = accentSubG_;
    out.accentSubB = accentSubB_;

    out.loopMode = static_cast<std::uint8_t>(loopMode_);
    out.audioQuality = static_cast<std::uint8_t>(preferredQuality_);
    out.queueIndex = queueIndex_;
    out.queueCount = static_cast<std::int32_t>(queue_.size());
    out.bitrateKbps = currentStream_.bitrateKbps;
    out.isTrial = currentStream_.isTrial ? 1u : 0u;
    out.lyricOffsetMs = lyricOffsetMs_;

    if (queueIndex_ >= 0 && queueIndex_ < static_cast<int>(queue_.size())) {
        const Track& t = queue_[queueIndex_];
        out.sourceId = static_cast<std::uint8_t>(t.source);
        if (out.durationSec <= 0.1 && t.durationSec > 0.0) {
            out.durationSec = t.durationSec;
        }
        bgCopyStr(out.trackId, sizeof(out.trackId), t.id);
        bgCopyStr(out.title, sizeof(out.title), t.title);
        bgCopyStr(out.artist, sizeof(out.artist), t.artist);
        bgCopyStr(out.album, sizeof(out.album), t.album);
        bgCopyStr(out.coverUrl, sizeof(out.coverUrl), t.coverUrl);
    }

    std::string msg = statusMessage_;
    if (audio_.state() == BgPlayState::Error) {
        std::string err = audio_.lastError();
        if (!err.empty()) msg = err;
    }
    // When the engine already failed with a classified cause but the controller's generic
    // banner is still showing, surface the precise cause label instead of "网络异常".
    if (out.errorKind != static_cast<std::uint8_t>(BgErrorKind::None) &&
        out.errorKind != static_cast<std::uint8_t>(BgErrorKind::Network) &&
        audio_.state() == BgPlayState::Error) {
        const BgErrorKind k = static_cast<BgErrorKind>(out.errorKind);
        if (msg.empty() || msg.find("网络异常") != std::string::npos) {
            msg = bgErrorKindLabel(k);
        }
    }
    bgCopyStr(out.statusMessage, sizeof(out.statusMessage), msg);
}

} // namespace folia::sys
