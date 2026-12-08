#include "folia/amll_lyrics.hpp"
#include "folia/json_safe.hpp"
#include "folia/lyric_parser.hpp"

#include <nlohmann/json.hpp>

namespace folia {
namespace {
constexpr const char* kAmllBaseUrl = "https://api.amll.dev";

std::string jsonElemToId(const nlohmann::json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number_unsigned()) return std::to_string(v.get<unsigned long long>());
    return {};
}
} // namespace

AmllLyricProvider::AmllLyricProvider(std::shared_ptr<IHttpClient> http)
    : http_(std::move(http)) {}

std::optional<LyricDocument> AmllLyricProvider::fetchByPlatformId(SourceId source, const std::string& songId) const {
    if (!http_ || songId.empty()) return std::nullopt;
    std::string paramKey;
    if (source == SourceId::Netease) paramKey = "ncmMusicId";
    else if (source == SourceId::QQ) paramKey = "qqMusicId";
    else return std::nullopt;

    HttpRequest req;
    req.url = std::string(kAmllBaseUrl) + "/v1/lyrics/get?" + paramKey + "=" + urlEncode(songId);
    req.timeoutMs = 5000;
    req.headers["User-Agent"] = "FoliaNX/0.1.4 (Switch)";

    auto resp = http_->send(req);
    if (!resp.ok() || resp.body.empty()) return std::nullopt;

    auto root = nlohmann::json::parse(resp.body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return std::nullopt;

    std::string lyricsText = jsonStr(root, "lyrics");
    if (lyricsText.empty()) {
        if (const auto* items = jsonArr(root, "items"); items && !items->empty()) {
            lyricsText = jsonStr((*items)[0], "lyrics");
        }
    }
    if (lyricsText.empty()) return std::nullopt;

    LyricDocument doc = LyricParser::parseAuto(lyricsText, "", "", "AMLL TTML");
    if (doc.lines.empty()) return std::nullopt;
    return doc;
}

std::optional<LyricDocument> AmllLyricProvider::searchAndFetch(const std::string& title, const std::string& artist) const {
    if (!http_ || title.empty()) return std::nullopt;

    std::string url = std::string(kAmllBaseUrl) + "/v1/lyrics/search?musicName=" + urlEncode(title) + "&pageSize=3";
    if (!artist.empty()) {
        url += "&artistName=" + urlEncode(artist);
    }

    HttpRequest req;
    req.url = url;
    req.timeoutMs = 5000;
    req.headers["User-Agent"] = "FoliaNX/0.1.4 (Switch)";

    auto resp = http_->send(req);
    if (!resp.ok() || resp.body.empty()) return std::nullopt;

    auto root = nlohmann::json::parse(resp.body, nullptr, false);
    const auto* items = jsonArr(root, "items");
    if (!items) return std::nullopt;

    for (const auto& item : *items) {
        if (const auto* ncmIds = jsonArr(item, "ncmMusicIds"); ncmIds && !ncmIds->empty()) {
            std::string id = jsonElemToId((*ncmIds)[0]);
            if (!id.empty()) {
                auto doc = fetchByPlatformId(SourceId::Netease, id);
                if (doc) return doc;
            }
        }
        if (const auto* qqIds = jsonArr(item, "qqMusicIds"); qqIds && !qqIds->empty()) {
            std::string id = jsonElemToId((*qqIds)[0]);
            if (!id.empty()) {
                auto doc = fetchByPlatformId(SourceId::QQ, id);
                if (doc) return doc;
            }
        }
    }
    return std::nullopt;
}

} // namespace folia
