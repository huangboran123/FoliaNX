#include "folia/sys/bg_controller.hpp"

#include "folia/crypto_vault.hpp"
#include "folia/json_safe.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

namespace folia::sys {
namespace {

using nlohmann::json;

constexpr const char* kVaultPath = "sdmc:/switch/FoliaNX/vault.fnx";
constexpr const char* kVaultLocalKey = "FoliaNX-Switch-Local-Session-Key-v1";
constexpr const char* kBgStatePath = "sdmc:/switch/FoliaNX/bg_state.json";

json trackToJson(const Track& t) {
    return json{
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
    static_cast<BgServiceController*>(arg)->workerLoop();
    return nullptr;
}
#endif

void BgServiceController::workerLoop() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(workerMutex_);
            workerCv_.wait(lock, [this]() { return stopping_.load(std::memory_order_acquire) || !workerQueue_.empty(); });
            if (stopping_.load(std::memory_order_acquire) && workerQueue_.empty()) break;
            task = std::move(workerQueue_.front());
            workerQueue_.pop_front();
        }
        if (task) {
            try {
                task();
            } catch (...) {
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
    pthread_attr_setstacksize(&attr, 128 * 1024);
    workerStarted_ = (pthread_create(&workerThread_, &attr, &BgServiceController::workerEntry, this) == 0);
    pthread_attr_destroy(&attr);
#else
    workerThread_ = std::thread(&BgServiceController::workerLoop, this);
    workerStarted_ = true;
#endif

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

void BgServiceController::reloadVaultAsync() {
    postWork([this]() { loadVaultLockedOrAsync(); }, false);
}

void BgServiceController::loadBgState() {
    std::ifstream ifs(kBgStatePath);
    if (!ifs) return;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    auto j = json::parse(oss.str(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;

    const float mv = static_cast<float>(std::clamp(jsonDouble(j, "music_volume", 0.85), 0.0, 1.0));
    const float gv = static_cast<float>(std::clamp(jsonDouble(j, "game_volume", 1.0), 0.0, 1.0));
    audio_.setMusicVolume(mv);
    audio_.setGameVolume(gv);

    std::lock_guard<std::mutex> lock(stateMutex_);
    loopMode_ = static_cast<BgLoopMode>(std::clamp(jsonInt(j, "loop_mode", 0), 0, 2));
    lyricPosition_ = static_cast<BgLyricPosition>(std::clamp(jsonInt(j, "lyric_position", 1), 0, 2));

    if (const json* qArr = jsonArr(j, "queue")) {
        queue_.clear();
        queue_.reserve(std::min<std::size_t>(qArr->size(), 256));
        for (const auto& item : *qArr) {
            if (queue_.size() >= 256) break;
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
}

void BgServiceController::saveBgState() {
    json j;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        j["music_volume"] = audio_.musicVolume();
        j["game_volume"] = audio_.gameVolume();
        j["loop_mode"] = static_cast<int>(loopMode_);
        j["lyric_position"] = static_cast<int>(lyricPosition_);
        j["queue_index"] = queueIndex_;
        json arr = json::array();
        const std::size_t limit = std::min<std::size_t>(queue_.size(), 256);
        for (std::size_t i = 0; i < limit; ++i) {
            arr.push_back(trackToJson(queue_[i]));
        }
        j["queue"] = std::move(arr);
    }

    std::error_code ec;
    std::filesystem::create_directories("sdmc:/switch/FoliaNX", ec);
    std::ofstream ofs(kBgStatePath, std::ios::trunc);
    if (ofs) {
        ofs << j.dump();
    }
}

bool BgServiceController::setQueueFromJson(const std::string& jsonUtf8, std::uint32_t startIndex, bool autoPlay) {
    auto j = json::parse(jsonUtf8, nullptr, false);
    const json* arr = j.is_array() ? &j : jsonArr(j, "tracks");
    if (!arr || arr->empty()) return false;

    std::vector<Track> parsed;
    parsed.reserve(std::min<std::size_t>(arr->size(), 256));
    for (const auto& item : *arr) {
        if (parsed.size() >= 256) break;
        Track t = trackFromJson(item);
        if (!t.id.empty() || !t.localPath.empty()) {
            parsed.push_back(std::move(t));
        }
    }
    if (parsed.empty()) return false;

    const int idx = std::clamp(static_cast<int>(startIndex), 0, static_cast<int>(parsed.size()) - 1);
    Track target;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        queue_ = std::move(parsed);
        queueIndex_ = idx;
        ++queueRevision_;
        target = queue_[idx];
        currentLyrics_ = LyricDocument{};
        statusMessage_ = autoPlay ? ("正在加载: " + target.title) : "队列已同步";
        gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }

    postWork([this, target, gen, autoPlay]() {
        saveBgState();
        if (autoPlay) {
            resolveAndStartTrack(target, gen);
        }
    }, true);
    return true;
}

std::string BgServiceController::exportQueueJson() const {
    json arr = json::array();
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        const std::size_t limit = std::min<std::size_t>(queue_.size(), 256);
        for (std::size_t i = 0; i < limit; ++i) {
            arr.push_back(trackToJson(queue_[i]));
        }
    }
    return arr.dump();
}

void BgServiceController::resolveAndStartTrack(const Track& track, std::uint64_t gen) {
    if (playGen_.load(std::memory_order_acquire) != gen || stopping_.load(std::memory_order_acquire)) {
        return;
    }

    AudioQuality pref;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        pref = preferredQuality_;
        statusMessage_ = std::string(sourceDisplayName(track.source)) + " · 正在解析音源...";
    }

    // Refresh vault lazily if online track & source not yet logged in
    if (track.source != SourceId::Local) {
        auto src = registry_.get(track.source);
        if (src && !src->getAccount().loggedIn) {
            loadVaultLockedOrAsync();
        }
    }

    auto src = registry_.get(track.source);
    if (!src) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusMessage_ = "未找到对应音源模块";
        return;
    }

    StreamInfo stream = src->resolveStream(track, pref);
    if (playGen_.load(std::memory_order_acquire) != gen) return;

    // Smart background codec compatibility: if Navidrome raw returns M4A/AAC, request 320k MP3 transcoding!
    if (track.source == SourceId::Navidrome && !stream.url.empty()) {
        const std::string fmt = toLowerCopy(stream.format);
        if (fmt == "m4a" || fmt == "aac" || fmt == "alac" || fmt == "opus") {
            stream = src->resolveStream(track, AudioQuality::ExHigh);
        }
    }

    if (stream.url.empty()) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusMessage_ = stream.error.empty() ? "未能解析可用音频流" : stream.error;
        audio_.stop();
        return;
    }

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        currentStream_ = stream;
        statusMessage_ = std::string(sourceDisplayName(track.source)) + " · " + audioQualityLabel(stream.actualQuality);
    }

    audio_.playStream(stream, track.durationSec);

    // Resolve synchronized lyrics right after audio stream starts (powers in-game floating lyrics!)
    if (playGen_.load(std::memory_order_acquire) != gen || stopping_.load(std::memory_order_acquire)) return;
    LyricDocument lyrics = registry_.resolveBestLyrics(track);
    if (playGen_.load(std::memory_order_acquire) != gen) return;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        currentLyrics_ = std::move(lyrics);
    }
}

void BgServiceController::playPause() {
    const BgPlayState st = audio_.state();
    if (st == BgPlayState::Playing || st == BgPlayState::Paused) {
        audio_.togglePause();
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
    audio_.setPaused(paused);
}

void BgServiceController::stop() {
    playGen_.fetch_add(1, std::memory_order_acq_rel);
    audio_.stop();
    std::lock_guard<std::mutex> lock(stateMutex_);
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
        currentLyrics_ = LyricDocument{};
        statusMessage_ = "正在切歌: " + next.title;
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
        currentLyrics_ = LyricDocument{};
        statusMessage_ = "正在切歌: " + prev.title;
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
        currentLyrics_ = LyricDocument{};
        statusMessage_ = "正在加载: " + target.title;
        gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    }
    postWork([this, target, gen]() {
        saveBgState();
        resolveAndStartTrack(target, gen);
    }, true);
}

void BgServiceController::seekSeconds(double targetSec) {
    audio_.seekTo(targetSec);
}

void BgServiceController::setMusicVolume(float vol) {
    audio_.setMusicVolume(vol);
    postWork([this]() { saveBgState(); }, false);
}

void BgServiceController::setGameVolume(float vol) {
    audio_.setGameVolume(vol);
    postWork([this]() { saveBgState(); }, false);
}

void BgServiceController::setLoopMode(BgLoopMode mode) {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        loopMode_ = mode;
    }
    postWork([this]() { saveBgState(); }, false);
}

void BgServiceController::setLyricPosition(BgLyricPosition pos) {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lyricPosition_ = pos;
    }
    postWork([this]() { saveBgState(); }, false);
}

void BgServiceController::setAudioQuality(AudioQuality q) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    preferredQuality_ = q;
}

void BgServiceController::setLyricOffsetMs(std::int32_t offsetMs) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    lyricOffsetMs_ = std::clamp(offsetMs, -5000, 5000);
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
            currentLyrics_ = LyricDocument{};
            gen = playGen_.fetch_add(1, std::memory_order_acq_rel) + 1;
        }
        saveBgState();
        resolveAndStartTrack(first, gen);
    }, true);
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

    const AudioBands bands = audio_.latestBands();
    out.bassEnergy = bands.bass;
    out.midEnergy = bands.mid;
    out.highEnergy = bands.treble;
    out.rmsEnergy = bands.peakPower;

    std::lock_guard<std::mutex> lock(stateMutex_);
    out.queueRevision = queueRevision_;
    out.loopMode = static_cast<std::uint8_t>(loopMode_);
    out.audioQuality = static_cast<std::uint8_t>(preferredQuality_);
    out.lyricPosition = static_cast<std::uint8_t>(lyricPosition_);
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

    // Active lyric line lookup at adjusted playback clock
    const double tSec = out.positionSec + static_cast<double>(lyricOffsetMs_) / 1000.0;
    if (!currentLyrics_.lines.empty()) {
        int activeIdx = -1;
        for (int i = 0; i < static_cast<int>(currentLyrics_.lines.size()); ++i) {
            if (currentLyrics_.lines[i].startSec <= tSec + 0.08) {
                activeIdx = i;
            } else {
                break;
            }
        }
        if (activeIdx >= 0) {
            bgCopyStr(out.currentLyric, sizeof(out.currentLyric), currentLyrics_.lines[activeIdx].text);
            bgCopyStr(out.currentLyricTrans, sizeof(out.currentLyricTrans), currentLyrics_.lines[activeIdx].translation);
            if (activeIdx + 1 < static_cast<int>(currentLyrics_.lines.size())) {
                bgCopyStr(out.nextLyric, sizeof(out.nextLyric), currentLyrics_.lines[activeIdx + 1].text);
            }
        } else {
            bgCopyStr(out.nextLyric, sizeof(out.nextLyric), currentLyrics_.lines[0].text);
        }
    }

    std::string msg = statusMessage_;
    if (audio_.state() == BgPlayState::Error) {
        std::string err = audio_.lastError();
        if (!err.empty()) msg = err;
    }
    bgCopyStr(out.statusMessage, sizeof(out.statusMessage), msg);
}

} // namespace folia::sys
