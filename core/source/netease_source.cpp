#include "folia/netease_source.hpp"
#include "folia/json_safe.hpp"
#include "folia/lyric_parser.hpp"
#include "folia/netease_crypto.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <random>

namespace folia {
namespace {

using json = nlohmann::json;

std::string upgradeHttps(std::string url) {
    if (url.rfind("http://", 0) == 0) {
        url.replace(0, 7, "https://");
    }
    return url;
}

std::string qualityToLevel(AudioQuality q) {
    switch (q) {
        case AudioQuality::Standard: return "standard";
        case AudioQuality::Higher:   return "higher";
        case AudioQuality::ExHigh:   return "exhigh";
        case AudioQuality::Lossless: return "lossless";
        case AudioQuality::HiRes:    return "hires";
    }
    return "exhigh";
}

AudioQuality levelToQuality(const std::string& level) {
    if (level == "hires" || level == "jymaster" || level == "sky") return AudioQuality::HiRes;
    if (level == "lossless") return AudioQuality::Lossless;
    if (level == "exhigh") return AudioQuality::ExHigh;
    if (level == "higher") return AudioQuality::Higher;
    return AudioQuality::Standard;
}

Track parseNeteaseTrack(const json& item) {
    Track t;
    t.source = SourceId::Netease;
    t.id = jsonIdStr(item, "id");
    t.title = jsonStr(item, "name");
    t.durationSec = jsonDouble(item, "dt", 0.0) / 1000.0;
    if (t.durationSec <= 0.0) {
        t.durationSec = jsonDouble(item, "duration", 0.0) / 1000.0;
    }

    const json* artists = jsonArr(item, "ar");
    if (!artists) artists = jsonArr(item, "artists");
    if (artists) {
        for (const auto& a : *artists) {
            std::string nm = jsonStr(a, "name");
            if (!nm.empty()) {
                if (!t.artist.empty()) t.artist += " / ";
                t.artist += nm;
            }
        }
    }

    const json* album = jsonObj(item, "al");
    if (!album) album = jsonObj(item, "album");
    if (album) {
        t.album = jsonStr(*album, "name");
        std::string pic = upgradeHttps(jsonStr(*album, "picUrl"));
        if (!pic.empty()) t.coverUrl = pic + "?param=500y500";
    }

    int fee = jsonInt(item, "fee", 0);
    t.isVip = (fee == 1 || fee == 4);
    t.playable = !t.id.empty();
    return t;
}

std::string extractCookieField(const std::string& cookie, const std::string& name) {
    const std::string needle = name + "=";
    std::size_t pos = 0;
    while (pos < cookie.size()) {
        std::size_t semi = cookie.find(';', pos);
        std::string part = (semi == std::string::npos) ? cookie.substr(pos) : cookie.substr(pos, semi - pos);
        std::size_t first = part.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            part = part.substr(first);
            if (part.rfind(needle, 0) == 0) {
                std::string val = part.substr(needle.size());
                while (!val.empty() && (val.back() == ' ' || val.back() == '\t' || val.back() == '\r' || val.back() == '\n')) {
                    val.pop_back();
                }
                return val;
            }
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    return {};
}

std::string extractCsrfToken(const std::string& cookie) {
    return extractCookieField(cookie, "__csrf");
}

std::int64_t nowUnixSec() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

long long nowUnixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string makeDeviceIdHex() {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<int> dist(0, 15);
    std::string out;
    out.reserve(32);
    for (int i = 0; i < 32; ++i) out.push_back(kHex[dist(gen)]);
    return out;
}

std::string makeRequestId() {
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<int> dist(0, 9999);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%lld_%04d", nowUnixMs(), dist(gen));
    return buf;
}

} // namespace

NeteaseDirectSource::NeteaseDirectSource(std::shared_ptr<IHttpClient> http)
    : http_(std::move(http)), deviceId_(makeDeviceIdHex()) {
    account_.source = SourceId::Netease;
    account_.statusText = "未登录（可匿名探索）";
}

void NeteaseDirectSource::setOnCredentialUpdated(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    onCredentialUpdated_ = std::move(cb);
}

void NeteaseDirectSource::notifyCredentialUpdated() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = onCredentialUpdated_;
    }
    if (cb) cb();
}

std::string NeteaseDirectSource::effectiveCookie() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string base = "os=pc; appver=8.10.90; channel=netease";
    if (!cookie_.empty()) {
        return base + "; " + cookie_;
    }
    return base;
}

HttpResponse NeteaseDirectSource::postWeapi(const std::string& url, const std::string& jsonBody) {
    if (!http_) return {};
    std::string cookie = effectiveCookie();
    std::string csrf = extractCsrfToken(cookie);

    auto payload = NeteaseCrypto::encryptWeapi(jsonBody);
    HttpRequest req;
    req.method = "POST";
    req.url = csrf.empty() ? url : (url + "?csrf_token=" + urlEncode(csrf));
    req.cookie = cookie;
    req.body = payload.formBody();
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    req.headers["Referer"] = "https://music.163.com/";
    req.headers["Origin"] = "https://music.163.com";

    auto resp = http_->send(req);
    bool cookieRotated = false;
    if (!resp.setCookies.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string merged = mergeCookies(cookie_, resp.setCookies);
        if (merged != cookie_) {
            cookie_ = std::move(merged);
            cookieRotated = true;
        }
    }
    if (cookieRotated) {
        notifyCredentialUpdated();
    }
    return resp;
}

HttpResponse NeteaseDirectSource::postEapi(const std::string& url, const std::string& apiPath, const std::string& jsonBody) {
    if (!http_) return {};
    const std::string effCookie = effectiveCookie();
    const std::string musicU = extractCookieField(effCookie, "MUSIC_U");
    const std::string musicA = extractCookieField(effCookie, "MUSIC_A");
    const std::string csrf = extractCookieField(effCookie, "__csrf");
    std::string devId;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        devId = deviceId_;
    }

    // NetEase EAPI gateway authenticates VIP entitlements from the encrypted inner `header` JSON
    // (especially `MUSIC_U` and `__csrf`), NOT only from the outer HTTP `Cookie` header!
    std::string enrichedBody = jsonBody;
    auto parsed = json::parse(jsonBody, nullptr, false);
    if (!parsed.is_discarded() && parsed.is_object()) {
        json innerHdr = {
            {"osver", ""},
            {"deviceId", devId},
            {"os", "pc"},
            {"appver", "8.10.90"},
            {"versioncode", "140"},
            {"mobilename", ""},
            {"buildver", std::to_string(nowUnixSec())},
            {"resolution", "1920x1080"},
            {"__csrf", csrf},
            {"channel", "netease"},
            {"requestId", makeRequestId()},
        };
        if (!musicU.empty()) innerHdr["MUSIC_U"] = musicU;
        if (!musicA.empty()) innerHdr["MUSIC_A"] = musicA;
        parsed["header"] = innerHdr.dump();
        enrichedBody = parsed.dump();
    }

    auto payload = NeteaseCrypto::encryptEapi(apiPath, enrichedBody);

    HttpRequest req;
    req.method = "POST";
    req.url = url;
    req.cookie = effCookie;
    req.body = payload.formBody();
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    req.headers["Referer"] = "https://music.163.com/";
    req.headers["User-Agent"] = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) NeteaseMusicDesktop/2.3.10";

    auto resp = http_->send(req);
    bool cookieRotated = false;
    if (!resp.setCookies.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string merged = mergeCookies(cookie_, resp.setCookies);
        if (merged != cookie_) {
            cookie_ = std::move(merged);
            cookieRotated = true;
        }
    }
    if (cookieRotated) {
        notifyCredentialUpdated();
    }
    if (resp.ok() && !resp.body.empty() && resp.body[0] != '{' && resp.body[0] != '[') {
        std::string plain = NeteaseCrypto::decryptEapiResponse(resp.body);
        if (!plain.empty()) resp.body = std::move(plain);
    }
    return resp;
}

std::vector<Playlist> NeteaseDirectSource::explorePlaylists() {
    struct ChartDef { const char* id; const char* name; const char* desc; };
    static constexpr ChartDef kCharts[] = {
        {"3778678",  "热歌榜", "网易云音乐全站热门单曲"},
        {"19723756", "飙升榜", "每日热度飙升最快单曲"},
        {"3779629",  "新歌榜", "最新发行华语与欧美新曲"},
        {"2884035",  "原创榜", "独立音乐人热门原创作品"},
    };

    std::vector<Playlist> out;
    for (const auto& c : kCharts) {
        Playlist pl;
        pl.source = SourceId::Netease;
        pl.kind = CollectionKind::Chart;
        pl.id = c.id;
        pl.name = c.name;
        pl.description = c.desc;
        pl.creator = "网易云官方榜单";
        out.push_back(std::move(pl));
    }

    // Fetch live personalized playlists if network available
    json reqBody = {{"limit", 12}, {"total", true}, {"n", 1000}};
    auto resp = postWeapi("https://music.163.com/weapi/personalized/playlist", reqBody.dump());
    if (resp.ok()) {
        auto root = json::parse(resp.body, nullptr, false);
        if (const json* result = jsonArr(root, "result")) {
            for (const auto& item : *result) {
                Playlist pl;
                pl.source = SourceId::Netease;
                pl.kind = CollectionKind::Playlist;
                pl.id = jsonIdStr(item, "id");
                pl.name = jsonStr(item, "name");
                pl.description = jsonStr(item, "copywriter");
                pl.coverUrl = upgradeHttps(jsonStr(item, "picUrl"));
                if (!pl.coverUrl.empty()) pl.coverUrl += "?param=400y400";
                pl.trackCount = jsonUInt(item, "trackCount", 0u);
                if (!pl.id.empty() && !pl.name.empty()) {
                    out.push_back(std::move(pl));
                }
            }
        }
    }
    return out;
}

std::vector<Track> NeteaseDirectSource::searchTracks(const std::string& keyword, int limit) {
    std::vector<Track> tracks;
    if (keyword.empty()) return tracks;

    json reqBody = {
        {"s", keyword},
        {"type", 1},
        {"limit", limit},
        {"offset", 0},
        {"total", true},
    };
    auto resp = postWeapi("https://music.163.com/weapi/cloudsearch/get/web", reqBody.dump());
    if (!resp.ok()) return tracks;

    auto root = json::parse(resp.body, nullptr, false);
    const json* result = jsonObj(root, "result");
    const json* songs = result ? jsonArr(*result, "songs") : nullptr;
    if (!songs) return tracks;

    for (const auto& item : *songs) {
        tracks.push_back(parseNeteaseTrack(item));
    }
    return tracks;
}

std::vector<Track> NeteaseDirectSource::fetchSongDetails(const std::vector<std::string>& ids) {
    std::vector<Track> tracks;
    if (ids.empty()) return tracks;

    // Fetch up to 200 tracks in chunks of 100 per request
    const std::size_t total = std::min<std::size_t>(ids.size(), 200);
    for (std::size_t offset = 0; offset < total; offset += 100) {
        const std::size_t end = std::min<std::size_t>(offset + 100, total);
        json cArray = json::array();
        for (std::size_t i = offset; i < end; ++i) {
            long long numId = std::strtoll(ids[i].c_str(), nullptr, 10);
            if (numId > 0) cArray.push_back({{"id", numId}});
        }
        if (cArray.empty()) continue;

        json reqBody = {{"c", cArray.dump()}};
        auto resp = postWeapi("https://music.163.com/weapi/v3/song/detail", reqBody.dump());
        if (!resp.ok()) continue;

        auto root = json::parse(resp.body, nullptr, false);
        if (const json* songs = jsonArr(root, "songs")) {
            for (const auto& item : *songs) {
                tracks.push_back(parseNeteaseTrack(item));
            }
        }
    }
    return tracks;
}

std::optional<Playlist> NeteaseDirectSource::getPlaylistDetail(const std::string& playlistId) {
    if (playlistId.empty()) return std::nullopt;
    json reqBody = {
        {"id", playlistId},
        {"n", 1000},
        {"s", 8},
    };
    auto resp = postWeapi("https://music.163.com/weapi/v6/playlist/detail", reqBody.dump());
    if (!resp.ok()) return std::nullopt;

    auto root = json::parse(resp.body, nullptr, false);
    const json* p = jsonObj(root, "playlist");
    if (!p) return std::nullopt;

    Playlist pl;
    pl.source = SourceId::Netease;
    pl.id = playlistId;
    pl.name = jsonStr(*p, "name");
    pl.description = jsonStr(*p, "description");
    pl.coverUrl = upgradeHttps(jsonStr(*p, "coverImgUrl"));
    if (!pl.coverUrl.empty()) pl.coverUrl += "?param=500y500";
    if (const json* creator = jsonObj(*p, "creator")) {
        pl.creator = jsonStr(*creator, "nickname");
    }
    pl.trackCount = jsonUInt(*p, "trackCount", 0u);

    if (const json* tracksArr = jsonArr(*p, "tracks")) {
        pl.tracks.reserve(tracksArr->size());
        for (const auto& item : *tracksArr) {
            pl.tracks.push_back(parseNeteaseTrack(item));
        }
    }

    // NetEase frequently truncates inline "tracks" (e.g. 10-20 songs) while placing full IDs in "trackIds".
    if (const json* trackIdsArr = jsonArr(*p, "trackIds")) {
        if (trackIdsArr->size() > pl.tracks.size()) {
            std::vector<std::string> ids;
            const std::size_t cap = std::min<std::size_t>(trackIdsArr->size(), 200);
            ids.reserve(cap);
            for (std::size_t i = 0; i < cap; ++i) {
                std::string id = jsonIdStr((*trackIdsArr)[i], "id");
                if (!id.empty()) ids.push_back(std::move(id));
            }
            if (!ids.empty()) {
                auto fullTracks = fetchSongDetails(ids);
                if (!fullTracks.empty()) {
                    pl.tracks = std::move(fullTracks);
                }
            }
        }
    }

    return pl;
}

std::vector<Playlist> NeteaseDirectSource::getUserPlaylists() {
    std::vector<Playlist> out;
    AccountProfile acc = getAccount();
    if (!acc.loggedIn || acc.userId.empty()) return out;

    json reqBody = {
        {"uid", acc.userId},
        {"limit", 60},
        {"offset", 0},
        {"includeVideo", false},
    };
    auto resp = postWeapi("https://music.163.com/weapi/user/playlist", reqBody.dump());
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    if (const json* lists = jsonArr(root, "playlist")) {
        for (const auto& p : *lists) {
            Playlist pl;
            pl.source = SourceId::Netease;
            pl.id = jsonIdStr(p, "id");
            pl.name = jsonStr(p, "name");
            pl.description = jsonStr(p, "description");
            pl.coverUrl = upgradeHttps(jsonStr(p, "coverImgUrl"));
            if (!pl.coverUrl.empty()) pl.coverUrl += "?param=400y400";
            pl.trackCount = jsonUInt(p, "trackCount", 0u);
            if (const json* creator = jsonObj(p, "creator")) {
                pl.creator = jsonStr(*creator, "nickname");
            }
            const int specialType = jsonInt(p, "specialType", 0);
            const bool subscribed = jsonBool(p, "subscribed", false);
            pl.isLiked = (specialType == 5);
            pl.isOwned = !subscribed;
            pl.kind = pl.isLiked ? CollectionKind::Liked
                                 : (subscribed ? CollectionKind::CollectedPlaylist : CollectionKind::OwnedPlaylist);
            if (!pl.id.empty() && !pl.name.empty()) {
                out.push_back(std::move(pl));
            }
        }
    }
    return out;
}

std::vector<Playlist> NeteaseDirectSource::getUserAlbums() {
    std::vector<Playlist> out;
    AccountProfile acc = getAccount();
    if (!acc.loggedIn) return out;

    json reqBody = {{"limit", 50}, {"offset", 0}, {"total", true}};
    auto resp = postWeapi("https://music.163.com/weapi/album/sublist", reqBody.dump());
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    if (const json* data = jsonArr(root, "data")) {
        for (const auto& a : *data) {
            Playlist al;
            al.source = SourceId::Netease;
            al.kind = CollectionKind::Album;
            al.id = jsonIdStr(a, "id");
            al.name = jsonStr(a, "name");
            al.coverUrl = upgradeHttps(jsonStr(a, "picUrl"));
            if (!al.coverUrl.empty()) al.coverUrl += "?param=400y400";
            al.trackCount = jsonUInt(a, "size", 0u);
            if (const json* artists = jsonArr(a, "artists"); artists && !artists->empty()) {
                al.creator = jsonStr((*artists)[0], "name");
            }
            if (!al.id.empty() && !al.name.empty()) {
                out.push_back(std::move(al));
            }
        }
    }
    return out;
}

std::optional<Playlist> NeteaseDirectSource::getAlbumDetail(const std::string& albumId) {
    if (albumId.empty()) return std::nullopt;
    auto resp = postWeapi("https://music.163.com/weapi/v1/album/" + urlEncode(albumId), "{}");
    if (!resp.ok()) return std::nullopt;

    auto root = json::parse(resp.body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return std::nullopt;

    Playlist al;
    al.source = SourceId::Netease;
    al.kind = CollectionKind::Album;
    al.id = albumId;
    if (const json* albumObj = jsonObj(root, "album")) {
        al.name = jsonStr(*albumObj, "name");
        al.description = jsonStr(*albumObj, "description");
        al.coverUrl = upgradeHttps(jsonStr(*albumObj, "picUrl"));
        if (!al.coverUrl.empty()) al.coverUrl += "?param=500y500";
        if (const json* artist = jsonObj(*albumObj, "artist")) {
            al.creator = jsonStr(*artist, "name");
        }
    }
    if (const json* songs = jsonArr(root, "songs")) {
        al.tracks.reserve(songs->size());
        for (const auto& s : *songs) {
            Track t = parseNeteaseTrack(s);
            if (t.coverUrl.empty()) t.coverUrl = al.coverUrl;
            al.tracks.push_back(std::move(t));
        }
    }
    al.trackCount = al.tracks.size();
    return al;
}

std::vector<Track> NeteaseDirectSource::getDailyRecommend() {
    std::vector<Track> out;
    auto resp = postWeapi("https://music.163.com/weapi/v3/discovery/recommend/songs", "{}");
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    const json* data = jsonObj(root, "data");
    const json* daily = data ? jsonArr(*data, "dailySongs") : nullptr;
    if (daily) {
        for (const auto& item : *daily) {
            out.push_back(parseNeteaseTrack(item));
        }
    }
    return out;
}

StreamInfo NeteaseDirectSource::resolveStream(const Track& track, AudioQuality preferred) {
    StreamInfo info;
    if (track.id.empty()) {
        info.error = "无效歌曲 ID";
        return info;
    }

    // Opportunistic periodic keep-alive before requesting VIP audio
    ensureSessionFresh(false);

    // Quality downgrade chain so Switch playback never fails if Hi-Res/FLAC isn't granted
    const std::vector<AudioQuality> candidates = [&]() {
        std::vector<AudioQuality> seq;
        if (preferred == AudioQuality::HiRes) seq.push_back(AudioQuality::HiRes);
        if (preferred >= AudioQuality::Lossless) seq.push_back(AudioQuality::Lossless);
        if (preferred >= AudioQuality::ExHigh) seq.push_back(AudioQuality::ExHigh);
        seq.push_back(AudioQuality::Standard);
        return seq;
    }();

    auto parseUrlResponse = [&](const std::string& body, AudioQuality reqQ, StreamInfo& out) -> bool {
        auto root = json::parse(body, nullptr, false);
        const json* dataArr = jsonArr(root, "data");
        if (!dataArr || dataArr->empty()) return false;
        const auto& entry = (*dataArr)[0];
        std::string url = upgradeHttps(jsonStr(entry, "url"));
        if (url.empty()) return false;
        out = StreamInfo{};
        out.url = url;
        out.format = jsonStr(entry, "type", "mp3");
        out.bitrateKbps = jsonInt(entry, "br", 0) / 1000;
        out.actualQuality = levelToQuality(jsonStr(entry, "level", qualityToLevel(reqQ)));
        out.isTrial = (jsonObj(entry, "freeTrialInfo") != nullptr);
        out.headers.emplace_back("Referer", "https://music.163.com/");
        return true;
    };

    auto tryResolvePass = [&](std::optional<StreamInfo>& trialFallback) -> std::optional<StreamInfo> {
        for (AudioQuality q : candidates) {
            json reqBody = {
                {"ids", "[" + track.id + "]"},
                {"level", qualityToLevel(q)},
                {"encodeType", "flac"},
            };
            auto resp = postEapi(
                "https://interface.music.163.com/eapi/song/enhance/player/url/v1",
                "/api/song/enhance/player/url/v1",
                reqBody.dump());
            StreamInfo cand;
            if (resp.ok() && parseUrlResponse(resp.body, q, cand)) {
                if (!cand.isTrial) return cand;
                if (!trialFallback) trialFallback = std::move(cand);
            }

            // Fallback channel: WEAPI v1 (authenticates via HTTP Cookie + csrf_token)
            auto wresp = postWeapi(
                "https://music.163.com/weapi/song/enhance/player/url/v1",
                reqBody.dump());
            if (wresp.ok() && parseUrlResponse(wresp.body, q, cand)) {
                if (!cand.isTrial) return cand;
                if (!trialFallback) trialFallback = std::move(cand);
            }
        }
        return std::nullopt;
    };

    std::optional<StreamInfo> trialFallback;
    if (auto full = tryResolvePass(trialFallback)) {
        return *full;
    }

    // If a signed-in account only received a trial clip (or empty URL), try refreshing login token once
    // and re-verify whether the session expired so we never silently downgrade an expired VIP session!
    bool hasCookie = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hasCookie = !extractCookieField(cookie_, "MUSIC_U").empty();
    }
    if (hasCookie) {
        if (ensureSessionFresh(true)) {
            if (auto fullRetry = tryResolvePass(trialFallback)) {
                return *fullRetry;
            }
        }
        refreshAccount();
    }

    if (trialFallback) {
        return *trialFallback;
    }

    const AccountProfile acc = getAccount();
    info.error = acc.authExpired
        ? "网易云登录已过期，请在设置页重新扫码登录"
        : "未能获取可用音频流（可能需要 VIP 账号或版权受限）";
    return info;
}

std::optional<LyricDocument> NeteaseDirectSource::fetchLyrics(const Track& track) {
    if (track.id.empty()) return std::nullopt;
    json reqBody = {
        {"id", track.id},
        {"cp", false},
        {"tv", 0},
        {"lv", 0},
        {"rv", 0},
        {"kv", 0},
        {"yv", 0},
        {"ytv", 0},
        {"yrv", 0},
    };
    auto resp = postEapi(
        "https://interface.music.163.com/eapi/song/lyric/v1",
        "/api/song/lyric/v1",
        reqBody.dump());
    if (!resp.ok()) return std::nullopt;

    auto root = json::parse(resp.body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return std::nullopt;

    const json* yrcObj = jsonObj(root, "yrc");
    const json* lrcObj = jsonObj(root, "lrc");
    const json* tlyricObj = jsonObj(root, "tlyric");
    const json* romalrcObj = jsonObj(root, "romalrc");

    std::string yrc = yrcObj ? jsonStr(*yrcObj, "lyric") : std::string();
    std::string lrc = lrcObj ? jsonStr(*lrcObj, "lyric") : std::string();
    std::string tlyric = tlyricObj ? jsonStr(*tlyricObj, "lyric") : std::string();
    std::string romalrc = romalrcObj ? jsonStr(*romalrcObj, "lyric") : std::string();

    if (!yrc.empty()) {
        LyricDocument doc = LyricParser::parseYrc(yrc, "网易云 YRC 逐字");
        if (!tlyric.empty()) LyricParser::mergeAuxiliaryTrack(doc, tlyric, false);
        if (!romalrc.empty()) LyricParser::mergeAuxiliaryTrack(doc, romalrc, true);
        if (!doc.lines.empty()) return doc;
    }
    if (!lrc.empty()) {
        LyricDocument doc = LyricParser::parseLrc(lrc, "网易云 LRC");
        if (!tlyric.empty()) LyricParser::mergeAuxiliaryTrack(doc, tlyric, false);
        if (!romalrc.empty()) LyricParser::mergeAuxiliaryTrack(doc, romalrc, true);
        if (!doc.lines.empty()) return doc;
    }
    return std::nullopt;
}

AccountProfile NeteaseDirectSource::getAccount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return account_;
}

bool NeteaseDirectSource::ensureSessionFresh(bool force) {
    if (!http_) return false;
    const std::int64_t now = nowUnixSec();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (extractCookieField(cookie_, "MUSIC_U").empty()) return false;
        if (!force && lastRefreshCheckSec_ > 0 && (now - lastRefreshCheckSec_) < 6 * 3600) {
            return false;
        }
        lastRefreshCheckSec_ = now;
    }

    auto resp = postWeapi("https://music.163.com/weapi/login/token/refresh", "{}");
    if (!resp.ok()) return false;
    auto root = json::parse(resp.body, nullptr, false);
    const int code = jsonInt(root, "code", -1);
    if (code == 200) {
        std::lock_guard<std::mutex> lock(mutex_);
        account_.authExpired = false;
        return true;
    }
    if (code == 301 || code == 302) {
        std::lock_guard<std::mutex> lock(mutex_);
        account_.loggedIn = false;
        account_.authExpired = true;
        account_.statusText = "登录已过期 · 请重新扫码";
    }
    return false;
}

bool NeteaseDirectSource::refreshAccount() {
    auto resp = postWeapi("https://music.163.com/weapi/w/nuser/account/get", "{}");
    if (!resp.ok()) return false;

    auto root = json::parse(resp.body, nullptr, false);
    const json* prof = jsonObj(root, "profile");
    if (!prof) {
        bool hadMusicU = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            hadMusicU = !extractCookieField(cookie_, "MUSIC_U").empty();
        }
        if (hadMusicU && ensureSessionFresh(true)) {
            resp = postWeapi("https://music.163.com/weapi/w/nuser/account/get", "{}");
            if (resp.ok()) {
                root = json::parse(resp.body, nullptr, false);
                prof = jsonObj(root, "profile");
            }
        }
    }
    if (!prof) {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool hadMusicU = !extractCookieField(cookie_, "MUSIC_U").empty();
        account_.loggedIn = false;
        account_.authExpired = hadMusicU;
        account_.statusText = hadMusicU ? "登录已过期 · 请重新扫码" : "未登录";
        return false;
    }

    std::string avatar = upgradeHttps(jsonStr(*prof, "avatarUrl"));
    if (avatar.empty()) {
        if (const json* accObj = jsonObj(root, "account")) {
            avatar = upgradeHttps(jsonStr(*accObj, "avatarUrl"));
        }
    }
    if (!avatar.empty() && avatar.find("music.126.net") != std::string::npos && avatar.find('?') == std::string::npos) {
        avatar += "?param=140y140";
    }

    std::lock_guard<std::mutex> lock(mutex_);
    account_.source = SourceId::Netease;
    account_.loggedIn = true;
    account_.authExpired = false;
    account_.userId = jsonIdStr(*prof, "userId");
    account_.nickname = jsonStr(*prof, "nickname", "网易云用户");
    account_.avatarUrl = std::move(avatar);
    account_.vipType = jsonInt(*prof, "vipType", 0);
    account_.statusText = account_.vipType > 0 ? "已登录 (VIP)" : "已登录";
    return true;
}

QrLoginSession NeteaseDirectSource::beginQrLogin() {
    QrLoginSession session;
    session.provider = QrLoginProvider::Netease;
    json reqBody = {{"type", 1}};
    auto resp = postWeapi("https://music.163.com/weapi/login/qrcode/unikey", reqBody.dump());
    if (!resp.ok()) {
        session.status = QrLoginStatus::Error;
        session.message = "获取二维码失败: " + resp.error;
        return session;
    }

    auto root = json::parse(resp.body, nullptr, false);
    std::string unikey = jsonStr(root, "unikey");
    if (unikey.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "网易云未返回有效 unikey";
        return session;
    }

    session.key = unikey;
    session.qrUrl = "https://music.163.com/login?codekey=" + unikey;
    session.status = QrLoginStatus::WaitingScan;
    session.message = "请使用手机网易云音乐 App 扫码登录";
    return session;
}

QrLoginSession NeteaseDirectSource::pollQrLogin(const std::string& key) {
    QrLoginSession session;
    session.provider = QrLoginProvider::Netease;
    session.key = key;
    if (key.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "无效登录 key";
        return session;
    }

    json reqBody = {{"key", key}, {"type", 1}};
    auto resp = postWeapi("https://music.163.com/weapi/login/qrcode/client/login", reqBody.dump());
    if (!resp.ok()) {
        session.status = QrLoginStatus::WaitingScan;
        session.message = "网络波动，继续轮询...";
        return session;
    }

    auto root = json::parse(resp.body, nullptr, false);
    int code = jsonInt(root, "code", -1);
    session.nickname = jsonStr(root, "nickname");

    if (code == 800) {
        session.status = QrLoginStatus::Expired;
        session.message = "二维码已过期，请刷新";
    } else if (code == 801) {
        session.status = QrLoginStatus::WaitingScan;
        session.message = "等待手机扫码...";
    } else if (code == 802) {
        session.status = QrLoginStatus::WaitingConfirm;
        session.message = "已扫码，请在手机上点击确认";
    } else if (code == 803) {
        session.status = QrLoginStatus::Authorized;
        session.message = "登录成功";
        session.cookie = getAuthCookie();
        refreshAccount();
    } else {
        session.status = QrLoginStatus::Error;
        session.message = jsonStr(root, "message", "登录状态异常");
    }
    return session;
}

void NeteaseDirectSource::setAuthCookie(const std::string& cookie) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cookie_ = cookie;
    }
    if (!cookie.empty()) {
        refreshAccount();
    }
}

std::string NeteaseDirectSource::getAuthCookie() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cookie_;
}

void NeteaseDirectSource::logout() {
    std::lock_guard<std::mutex> lock(mutex_);
    cookie_.clear();
    account_ = AccountProfile{};
    account_.source = SourceId::Netease;
    account_.statusText = "已退出登录";
}

} // namespace folia
