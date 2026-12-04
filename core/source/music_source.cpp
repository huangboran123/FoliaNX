#include "folia/music_source.hpp"

namespace folia {

OmniSourceRegistry::OmniSourceRegistry(std::shared_ptr<AmllLyricProvider> amll)
    : amll_(std::move(amll)) {}

void OmniSourceRegistry::registerSource(std::shared_ptr<IMusicSource> source) {
    if (!source) return;
    sources_[source->id()] = std::move(source);
}

std::shared_ptr<IMusicSource> OmniSourceRegistry::get(SourceId id) const {
    auto it = sources_.find(id);
    return (it == sources_.end()) ? nullptr : it->second;
}

std::vector<std::shared_ptr<IMusicSource>> OmniSourceRegistry::allSources() const {
    std::vector<std::shared_ptr<IMusicSource>> list;
    list.reserve(sources_.size());
    for (const auto& [k, v] : sources_) {
        list.push_back(v);
    }
    return list;
}

LyricDocument OmniSourceRegistry::resolveBestLyrics(const Track& track) const {
    std::optional<LyricDocument> primaryDoc;
    if (auto src = get(track.source)) {
        primaryDoc = src->fetchLyrics(track);
        // If native source already gave rich word-by-word lyrics, return directly
        if (primaryDoc && !primaryDoc->lines.empty() && primaryDoc->hasWordTiming) {
            return *primaryDoc;
        }
    }

    // Try AMLL TTML DB for word-by-word animated lyrics (Folia's signature enhancement)
    if (amll_) {
        if (track.source == SourceId::Netease || track.source == SourceId::QQ) {
            if (auto amllDoc = amll_->fetchByPlatformId(track.source, track.id)) {
                return *amllDoc;
            }
        }
        if (!track.title.empty()) {
            if (auto amllDoc = amll_->searchAndFetch(track.title, track.artist)) {
                return *amllDoc;
            }
        }
    }

    if (primaryDoc && !primaryDoc->lines.empty()) {
        return *primaryDoc;
    }

    // Cross-source fallback for local files (try Netease search & lyrics when online)
    if (track.source == SourceId::Local && !track.title.empty()) {
        if (auto ncm = get(SourceId::Netease)) {
            auto hits = ncm->searchTracks(track.title + " " + track.artist, 3);
            if (!hits.empty()) {
                if (auto doc = ncm->fetchLyrics(hits.front())) {
                    return *doc;
                }
            }
        }
    }

    LyricDocument empty;
    empty.sourceLabel = "暂无歌词";
    return empty;
}

} // namespace folia
