#include "folia/navidrome_source.hpp"
#include "folia/crypto_vault.hpp"
#include "folia/json_safe.hpp"
#include "folia/lyric_parser.hpp"

#include <nlohmann/json.hpp>

namespace folia {
namespace {

using json = nlohmann::json;

Track parseSubsonicSong(const json& s, const std::string& coverUrl) {
    Track t;
    t.source = SourceId::Navidrome;
    t.id = jsonIdStr(s, "id");
    t.title = jsonStr(s, "title");
    t.artist = jsonStr(s, "artist");
    t.album = jsonStr(s, "album");
    t.durationSec = jsonDouble(s, "duration", 0.0);
    t.extraMid = jsonStr(s, "suffix", "mp3");
    t.coverUrl = coverUrl;
    t.playable = !t.id.empty();
    return t;
}

} // namespace

NavidromeDirectSource::NavidromeDirectSource(std::shared_ptr<IHttpClient> http)
    : http_(std::move(http)) {}

void NavidromeDirectSource::configure(const NavidromeConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = config;
    if (!config_.serverUrl.empty() && config_.serverUrl.find("://") == std::string::npos) {
        config_.serverUrl = "http://" + config_.serverUrl;
    }
    while (!config_.serverUrl.empty() && config_.serverUrl.back() == '/') {
        config_.serverUrl.pop_back();
    }
    connected_ = false;
}

NavidromeConfig NavidromeDirectSource::config() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

bool NavidromeDirectSource::isConfigured() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !config_.serverUrl.empty() && !config_.username.empty() && !config_.password.empty();
}

std::string NavidromeDirectSource::buildRestUrl(const std::string& endpoint, const std::string& extraQuery) const {
    NavidromeConfig cfg;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cfg = config_;
    }
    const std::string salt = randomAlnum(10);
    const std::string token = md5Hex(cfg.password + salt);
    std::string url = cfg.serverUrl + "/rest/" + endpoint
        + "?u=" + urlEncode(cfg.username)
        + "&t=" + token
        + "&s=" + salt
        + "&v=1.16.1&c=FoliaNX&f=json";
    if (!extraQuery.empty()) url += "&" + extraQuery;
    return url;
}

bool NavidromeDirectSource::ping() {
    if (!http_ || !isConfigured()) return false;
    HttpRequest req;
    req.url = buildRestUrl("ping.view");
    auto resp = http_->send(req);
    bool ok = false;
    if (resp.ok()) {
        auto root = json::parse(resp.body, nullptr, false);
        const json* sub = jsonObj(root, "subsonic-response");
        ok = (sub != nullptr && jsonStr(*sub, "status") == "ok");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    connected_ = ok;
    return ok;
}

std::vector<Playlist> NavidromeDirectSource::explorePlaylists() {
    std::vector<Playlist> out;
    if (!http_ || !isConfigured()) return out;

    const std::string fallbackOwner = config().username;
    HttpRequest req;
    req.url = buildRestUrl("getPlaylists.view");
    auto resp = http_->send(req);
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    const json* sub = jsonObj(root, "subsonic-response");
    const json* pls = sub ? jsonObj(*sub, "playlists") : nullptr;
    const json* lists = pls ? jsonArr(*pls, "playlist") : nullptr;
    if (lists) {
        for (const auto& p : *lists) {
            Playlist pl;
            pl.source = SourceId::Navidrome;
            pl.id = jsonIdStr(p, "id");
            pl.name = jsonStr(p, "name");
            pl.trackCount = jsonUInt(p, "songCount", 0u);
            pl.creator = jsonStr(p, "owner", fallbackOwner);
            std::string coverId = jsonIdStr(p, "coverArt");
            if (!coverId.empty()) {
                pl.coverUrl = buildRestUrl("getCoverArt.view", "id=" + urlEncode(coverId) + "&size=500");
            }
            out.push_back(std::move(pl));
        }
    }
    return out;
}

std::vector<Track> NavidromeDirectSource::searchTracks(const std::string& keyword, int limit) {
    std::vector<Track> out;
    if (!http_ || !isConfigured() || keyword.empty()) return out;

    HttpRequest req;
    req.url = buildRestUrl(
        "search3.view",
        "query=" + urlEncode(keyword) + "&songCount=" + std::to_string(limit) + "&artistCount=0&albumCount=0");
    auto resp = http_->send(req);
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    const json* sub = jsonObj(root, "subsonic-response");
    const json* sr3 = sub ? jsonObj(*sub, "searchResult3") : nullptr;
    const json* songs = sr3 ? jsonArr(*sr3, "song") : nullptr;
    if (songs) {
        for (const auto& s : *songs) {
            std::string coverId = jsonIdStr(s, "coverArt");
            std::string cover = coverId.empty()
                ? std::string()
                : buildRestUrl("getCoverArt.view", "id=" + urlEncode(coverId) + "&size=500");
            out.push_back(parseSubsonicSong(s, cover));
        }
    }
    return out;
}

std::optional<Playlist> NavidromeDirectSource::getPlaylistDetail(const std::string& playlistId) {
    if (!http_ || !isConfigured() || playlistId.empty()) return std::nullopt;
    HttpRequest req;
    req.url = buildRestUrl("getPlaylist.view", "id=" + urlEncode(playlistId));
    auto resp = http_->send(req);
    if (!resp.ok()) return std::nullopt;

    auto root = json::parse(resp.body, nullptr, false);
    const json* sub = jsonObj(root, "subsonic-response");
    const json* p = sub ? jsonObj(*sub, "playlist") : nullptr;
    if (!p) return std::nullopt;

    Playlist pl;
    pl.source = SourceId::Navidrome;
    pl.id = playlistId;
    pl.name = jsonStr(*p, "name");
    pl.trackCount = jsonUInt(*p, "songCount", 0u);
    if (const json* entries = jsonArr(*p, "entry")) {
        for (const auto& s : *entries) {
            std::string coverId = jsonIdStr(s, "coverArt");
            std::string cover = coverId.empty()
                ? std::string()
                : buildRestUrl("getCoverArt.view", "id=" + urlEncode(coverId) + "&size=500");
            pl.tracks.push_back(parseSubsonicSong(s, cover));
        }
    }
    return pl;
}

StreamInfo NavidromeDirectSource::resolveStream(const Track& track, AudioQuality preferred) {
    StreamInfo info;
    if (!isConfigured() || track.id.empty()) {
        info.error = "Navidrome 未配置";
        return info;
    }
    std::string extra = "id=" + urlEncode(track.id);
    if (preferred == AudioQuality::Standard) {
        extra += "&maxBitRate=128&format=mp3";
    } else if (preferred == AudioQuality::ExHigh) {
        extra += "&maxBitRate=320&format=mp3";
    } else {
        extra += "&format=raw";
    }
    info.url = buildRestUrl("stream.view", extra);
    info.format = track.extraMid.empty() ? "flac" : track.extraMid;
    info.actualQuality = preferred;
    return info;
}

std::optional<LyricDocument> NavidromeDirectSource::fetchLyrics(const Track& track) {
    if (!http_ || !isConfigured() || track.id.empty()) return std::nullopt;
    HttpRequest req;
    req.url = buildRestUrl("getLyricsBySongId.view", "id=" + urlEncode(track.id));
    auto resp = http_->send(req);
    if (!resp.ok()) return std::nullopt;

    auto root = json::parse(resp.body, nullptr, false);
    const json* sub = jsonObj(root, "subsonic-response");
    const json* ll = sub ? jsonObj(*sub, "lyricsList") : nullptr;
    const json* structured = ll ? jsonArr(*ll, "structuredLyrics") : nullptr;
    if (!structured || structured->empty()) return std::nullopt;

    const auto& entry = (*structured)[0];
    const json* lines = jsonArr(entry, "line");
    if (!lines) return std::nullopt;

    LyricDocument doc;
    doc.sourceLabel = "OpenSubsonic 结构化歌词";
    for (const auto& ln : *lines) {
        LyricLine line;
        line.startSec = jsonDouble(ln, "start", 0.0) / 1000.0;
        line.text = jsonStr(ln, "value");
        if (!line.text.empty()) doc.lines.push_back(std::move(line));
    }
    if (doc.lines.empty()) return std::nullopt;
    for (std::size_t i = 0; i < doc.lines.size(); ++i) {
        doc.lines[i].endSec = (i + 1 < doc.lines.size()) ? doc.lines[i + 1].startSec : (doc.lines[i].startSec + 4.0);
    }
    return doc;
}

AccountProfile NavidromeDirectSource::getAccount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    AccountProfile p;
    p.source = SourceId::Navidrome;
    p.loggedIn = connected_;
    p.nickname = config_.username;
    bool configured = !config_.serverUrl.empty() && !config_.username.empty() && !config_.password.empty();
    p.statusText = connected_ ? ("已连接 " + config_.serverUrl) : (configured ? "已配置，待测试连接" : "未配置");
    return p;
}

void NavidromeDirectSource::logout() {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = NavidromeConfig{};
    connected_ = false;
}

} // namespace folia
