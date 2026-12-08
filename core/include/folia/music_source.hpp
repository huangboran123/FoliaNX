#pragma once

#include "folia/amll_lyrics.hpp"
#include "folia/types.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace folia {

// Unified Omni Music Source contract inspired by Folia's Folium 2 architecture
class IMusicSource {
public:
    virtual ~IMusicSource() = default;

    virtual SourceId id() const = 0;
    virtual std::string name() const = 0;
    virtual bool supportsQrLogin() const { return false; }

    virtual std::vector<Playlist> explorePlaylists() = 0;
    virtual std::vector<Track> searchTracks(const std::string& keyword, int limit = 30) = 0;
    virtual std::optional<Playlist> getPlaylistDetail(const std::string& playlistId) = 0;
    virtual std::vector<Playlist> getUserPlaylists() { return {}; }
    virtual std::vector<Playlist> getUserAlbums() { return {}; }
    virtual std::optional<Playlist> getAlbumDetail(const std::string& /*albumId*/) { return std::nullopt; }
    virtual std::vector<Track> getDailyRecommend() { return {}; }

    virtual std::optional<Playlist> getCollectionDetail(const Playlist& collection) {
        if (collection.kind == CollectionKind::Album) {
            return getAlbumDetail(collection.id);
        }
        if (collection.kind == CollectionKind::DailyRecommend) {
            Playlist pl = collection;
            pl.tracks = getDailyRecommend();
            pl.trackCount = pl.tracks.size();
            return pl;
        }
        return getPlaylistDetail(collection.id);
    }

    virtual StreamInfo resolveStream(const Track& track, AudioQuality preferred) = 0;
    virtual std::optional<LyricDocument> fetchLyrics(const Track& track) = 0;

    virtual AccountProfile getAccount() const {
        AccountProfile p;
        p.source = id();
        return p;
    }
    virtual QrLoginSession beginQrLogin() { return {}; }
    virtual QrLoginSession pollQrLogin(const std::string& /*key*/) { return {}; }
    virtual void setAuthCookie(const std::string& /*cookie*/) {}
    virtual std::string getAuthCookie() const { return {}; }
    virtual bool ensureSessionFresh(bool /*force*/ = false) { return false; }
    virtual void setOnCredentialUpdated(std::function<void()> /*cb*/) {}
    virtual void logout() {}
};

class OmniSourceRegistry {
public:
    explicit OmniSourceRegistry(std::shared_ptr<AmllLyricProvider> amll = nullptr);

    void registerSource(std::shared_ptr<IMusicSource> source);
    std::shared_ptr<IMusicSource> get(SourceId id) const;
    std::vector<std::shared_ptr<IMusicSource>> allSources() const;

    // Resolves best available lyrics with automatic cross-source + AMLL TTML fallback
    LyricDocument resolveBestLyrics(const Track& track) const;

private:
    std::map<SourceId, std::shared_ptr<IMusicSource>> sources_;
    std::shared_ptr<AmllLyricProvider> amll_;
};

} // namespace folia
