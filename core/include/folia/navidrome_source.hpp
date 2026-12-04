#pragma once

#include "folia/http_client.hpp"
#include "folia/music_source.hpp"

#include <memory>
#include <mutex>
#include <string>

namespace folia {

struct NavidromeConfig {
    std::string serverUrl;
    std::string username;
    std::string password;
};

// Direct Subsonic / OpenSubsonic v1.16.1 REST client (matching Folia's navidromeService.ts)
class NavidromeDirectSource final : public IMusicSource {
public:
    explicit NavidromeDirectSource(std::shared_ptr<IHttpClient> http);

    void configure(const NavidromeConfig& config);
    NavidromeConfig config() const;
    bool isConfigured() const;
    bool ping();

    SourceId id() const override { return SourceId::Navidrome; }
    std::string name() const override { return "Navidrome"; }

    std::vector<Playlist> explorePlaylists() override;
    std::vector<Track> searchTracks(const std::string& keyword, int limit = 30) override;
    std::optional<Playlist> getPlaylistDetail(const std::string& playlistId) override;
    StreamInfo resolveStream(const Track& track, AudioQuality preferred) override;
    std::optional<LyricDocument> fetchLyrics(const Track& track) override;
    AccountProfile getAccount() const override;
    void logout() override;

private:
    std::string buildRestUrl(const std::string& endpoint, const std::string& extraQuery = "") const;

    std::shared_ptr<IHttpClient> http_;
    mutable std::mutex mutex_;
    NavidromeConfig config_;
    bool connected_ = false;
};

} // namespace folia
