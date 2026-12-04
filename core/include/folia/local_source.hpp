#pragma once

#include "folia/music_source.hpp"

#include <string>
#include <vector>

namespace folia {

class LocalMusicSource final : public IMusicSource {
public:
    explicit LocalMusicSource(std::string rootDir = "sdmc:/music");

    void setRootDir(const std::string& dir);
    const std::string& rootDir() const { return rootDir_; }
    void rescan();
    const std::vector<Track>& libraryTracks() const { return tracks_; }

    SourceId id() const override { return SourceId::Local; }
    std::string name() const override { return "本地曲库"; }

    std::vector<Playlist> explorePlaylists() override;
    std::vector<Track> searchTracks(const std::string& keyword, int limit = 30) override;
    std::optional<Playlist> getPlaylistDetail(const std::string& playlistId) override;
    StreamInfo resolveStream(const Track& track, AudioQuality preferred) override;
    std::optional<LyricDocument> fetchLyrics(const Track& track) override;

    // Extracts embedded cover art bytes (JPEG/PNG) if present via FFmpeg
    static std::vector<std::uint8_t> extractEmbeddedCover(const std::string& filePath);

private:
    static bool isSupportedAudioExt(const std::string& extLower);
    static Track probeFile(const std::string& fullPath);

    std::string rootDir_;
    std::vector<Track> tracks_;
    bool scanned_ = false;
};

} // namespace folia
