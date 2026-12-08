#pragma once

#include "folia/http_client.hpp"
#include "folia/music_source.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace folia {

struct QqAndroidDevice {
    std::string display;
    std::string fingerprint;
    std::string procVersion;
    std::string imei;
    std::string androidId;
    std::string openUdid;
    std::string qimei;
    std::string qimei36;
    std::int64_t qimeiSavedAtSec = 0;
    std::string sessionUid;
    std::string sessionSid;
};

struct QqCredential {
    std::string strMusicId;   // Canonical non-zero account ID (19-digit on WeChat, QQ uin on QQ)
    std::string rawMusicId;
    std::string musickey;
    std::string encryptUin;   // Required for CgiGetPlaylistFavInfo (collected) & CgiGetDiss (liked/owned)
    std::string openid;
    std::string unionid;
    std::string refreshKey;
    std::string refreshToken;
    std::int64_t musickeyCreateTime = 0; // Unix seconds when musickey was issued/refreshed
    std::int64_t keyExpiresIn = 0;       // Lifetime in seconds (~259200s = 3 days when omitted)
    int loginType = 2;                   // 1 = WeChat, 2 = QQ
    std::string nickname;
    std::string avatarUrl;

    bool valid() const {
        return !strMusicId.empty() && strMusicId != "0" && !musickey.empty();
    }
    bool canSilentRefresh() const {
        return valid() && (!refreshKey.empty() || !refreshToken.empty());
    }
};

// Zero-backend direct HTTPS client to QQ Music, protocol-aligned with folia-major / qq-music-api 3.3.9:
// - Synthetic Android device + QIMEI bootstrap (mbedTLS RSAES-PKCS1-v1_5 + AES-128-CBC + MD5)
// - Native QQ QR login (ptlogin.js exact flow) & WeChat QR login (wechatLogin.js exact flow)
// - Full credential persistence including encryptUin, str_musicid & silent refresh
// - Liked songs (dirid=201), Owned playlists (CgiGetDiss), Collected playlists (CgiGetPlaylistFavInfo),
//   Favorite albums, Daily 30 recommend (dirid=202), authenticated 2-segment UrlGetVkey playback & lyrics
class QqDirectSource final : public IMusicSource {
public:
    explicit QqDirectSource(std::shared_ptr<IHttpClient> http);

    SourceId id() const override { return SourceId::QQ; }
    std::string name() const override { return "QQ 音乐"; }
    bool supportsQrLogin() const override { return true; }

    std::vector<Playlist> explorePlaylists() override;
    std::vector<Track> searchTracks(const std::string& keyword, int limit = 30) override;
    std::optional<Playlist> getPlaylistDetail(const std::string& playlistId) override;
    std::optional<Playlist> getCollectionDetail(const Playlist& collection) override;
    std::vector<Playlist> getUserPlaylists() override;
    std::vector<Playlist> getUserAlbums() override;
    std::optional<Playlist> getAlbumDetail(const std::string& albumMid) override;
    std::vector<Track> getDailyRecommend() override;
    StreamInfo resolveStream(const Track& track, AudioQuality preferred) override;
    std::optional<LyricDocument> fetchLyrics(const Track& track) override;

    AccountProfile getAccount() const override;
    void setAuthCookie(const std::string& cookie) override;
    std::string getAuthCookie() const override;
    bool ensureSessionFresh(bool force = false) override;
    void setOnCredentialUpdated(std::function<void()> cb) override;
    void logout() override;

    bool refreshAccount();
    QrLoginSession beginQrLogin() override { return beginQqQrLogin(); }
    QrLoginSession pollQrLogin(const std::string& key) override { return pollQqQrLogin(key); }
    QrLoginSession beginQqQrLogin();
    QrLoginSession pollQqQrLogin(const std::string& qrsig);
    QrLoginSession beginWechatQrLogin();
    QrLoginSession pollWechatQrLogin(const std::string& uuid);

private:
    struct MusicuCallResult {
        bool ok = false;
        int globalCode = -1;
        int upstreamCode = -1;
        std::string dataJson;
    };

    void ensureDeviceInitializedLocked();
    void ensureQimeiAndSession();
    bool bootstrapQimei(QqAndroidDevice& device, std::int64_t signedAtSec, std::int64_t* outClockSkewSec = nullptr);
    bool refreshAndroidSession(QqAndroidDevice& device);

    MusicuCallResult callAndroidMusicu(
        const std::string& module,
        const std::string& method,
        const std::string& paramJson,
        bool withCredential = true,
        int overrideLoginType = 0,
        int overrideCt = 0,
        int overrideCv = 0);

    MusicuCallResult callWebPlayerMusicu(
        const std::string& module,
        const std::string& method,
        const std::string& paramJson);

    HttpResponse postRawMusicu(const std::string& payloadJson, const std::string& userAgent, bool sendCookie) const;

    bool parseCredentialResponse(const std::string& dataJson, int defaultLoginType, const std::string& fallbackNickname);
    bool exchangeQqAuthCode(const std::string& code, const std::string& fallbackNickname);
    bool exchangeWechatAuthCode(const std::string& code);
    std::optional<Playlist> readOwnedOrLikedDiss(long long disstid, int dirId, const std::string& fallbackName);
    std::optional<Playlist> readUniformDiss(long long disstid, const std::string& fallbackName);

    std::string buildCookieHeaderLocked() const;
    void syncAccountProfileLocked();
    void notifyCredentialUpdated();

    std::shared_ptr<IHttpClient> http_;
    mutable std::mutex mutex_;
    QqAndroidDevice device_;
    QqCredential cred_;
    AccountProfile account_;
    bool authExpired_ = false;
    std::int64_t lastRefreshCheckSec_ = 0;
    std::function<void()> onCredentialUpdated_;
    int wxLastErrcode_ = 0;
};

} // namespace folia
