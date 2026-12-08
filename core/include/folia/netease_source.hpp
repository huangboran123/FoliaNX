#pragma once

#include "folia/http_client.hpp"
#include "folia/music_source.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace folia {

// 100% native Switch direct HTTPS client for Netease Cloud Music (WEAPI + EAPI via mbedTLS)
class NeteaseDirectSource final : public IMusicSource {
public:
    explicit NeteaseDirectSource(std::shared_ptr<IHttpClient> http);

    SourceId id() const override { return SourceId::Netease; }
    std::string name() const override { return "网易云音乐"; }
    bool supportsQrLogin() const override { return true; }

    std::vector<Playlist> explorePlaylists() override;
    std::vector<Track> searchTracks(const std::string& keyword, int limit = 30) override;
    std::optional<Playlist> getPlaylistDetail(const std::string& playlistId) override;
    std::vector<Playlist> getUserPlaylists() override;
    std::vector<Playlist> getUserAlbums() override;
    std::optional<Playlist> getAlbumDetail(const std::string& albumId) override;
    std::vector<Track> getDailyRecommend() override;

    StreamInfo resolveStream(const Track& track, AudioQuality preferred) override;
    std::optional<LyricDocument> fetchLyrics(const Track& track) override;

    AccountProfile getAccount() const override;
    bool refreshAccount();
    bool ensureSessionFresh(bool force = false) override;
    void setOnCredentialUpdated(std::function<void()> cb) override;

    QrLoginSession beginQrLogin() override;
    QrLoginSession pollQrLogin(const std::string& key) override;

    void setAuthCookie(const std::string& cookie) override;
    std::string getAuthCookie() const override;
    void logout() override;

private:
    HttpResponse postWeapi(const std::string& url, const std::string& jsonBody);
    HttpResponse postEapi(const std::string& url, const std::string& apiPath, const std::string& jsonBody);
    std::vector<Track> fetchSongDetails(const std::vector<std::string>& ids);
    std::string effectiveCookie() const;
    void notifyCredentialUpdated();

    std::shared_ptr<IHttpClient> http_;
    mutable std::mutex mutex_;
    std::string cookie_;
    std::string deviceId_;
    std::int64_t lastRefreshCheckSec_ = 0;
    AccountProfile account_;
    std::function<void()> onCredentialUpdated_;
};

} // namespace folia
