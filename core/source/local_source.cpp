#include "folia/local_source.hpp"
#include "folia/lyric_parser.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>

#if defined(FOLIANX_HAS_FFMPEG)
extern "C" {
#include <libavformat/avformat.h>
}
#endif

namespace folia {
namespace fs = std::filesystem;

namespace {

std::string toLowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string readTextFile(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return {};
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

} // namespace

LocalMusicSource::LocalMusicSource(std::string rootDir)
    : rootDir_(std::move(rootDir)) {}

void LocalMusicSource::setRootDir(const std::string& dir) {
    rootDir_ = dir;
    scanned_ = false;
}

bool LocalMusicSource::isSupportedAudioExt(const std::string& extLower) {
    return extLower == ".mp3" || extLower == ".flac" || extLower == ".m4a" ||
           extLower == ".aac" || extLower == ".ogg" || extLower == ".opus" ||
           extLower == ".wav" || extLower == ".alac" || extLower == ".wma" ||
           extLower == ".aiff" || extLower == ".aif" || extLower == ".aifc" ||
           extLower == ".mp4" || extLower == ".m4b" || extLower == ".oga";
}

Track LocalMusicSource::probeFile(const std::string& fullPath) {
    Track t;
    t.source = SourceId::Local;
    t.id = fullPath;
    t.localPath = fullPath;
    t.coverUrl = "local://" + fullPath;
    t.playable = true;

    fs::path p(fullPath);
    std::string stem = p.stem().u8string();
    auto dash = stem.find(" - ");
    if (dash != std::string::npos) {
        t.artist = stem.substr(0, dash);
        t.title = stem.substr(dash + 3);
    } else {
        t.title = stem;
        t.artist = p.parent_path().filename().u8string();
    }
    t.album = p.parent_path().filename().u8string();

#if defined(FOLIANX_HAS_FFMPEG)
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, fullPath.c_str(), nullptr, nullptr) == 0 && fmt) {
        if (avformat_find_stream_info(fmt, nullptr) >= 0) {
            if (fmt->duration > 0) {
                t.durationSec = static_cast<double>(fmt->duration) / static_cast<double>(AV_TIME_BASE);
            }
            if (fmt->metadata) {
                if (AVDictionaryEntry* e = av_dict_get(fmt->metadata, "title", nullptr, 0); e && e->value && *e->value)
                    t.title = e->value;
                if (AVDictionaryEntry* e = av_dict_get(fmt->metadata, "artist", nullptr, 0); e && e->value && *e->value)
                    t.artist = e->value;
                if (AVDictionaryEntry* e = av_dict_get(fmt->metadata, "album", nullptr, 0); e && e->value && *e->value)
                    t.album = e->value;
            }
        }
        avformat_close_input(&fmt);
    }
#endif
    return t;
}

void LocalMusicSource::rescan() {
    tracks_.clear();
    scanned_ = true;
    std::error_code ec;
    if (rootDir_.empty() || !fs::exists(rootDir_, ec)) return;

    for (auto it = fs::recursive_directory_iterator(rootDir_, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::string ext = toLowerCopy(it->path().extension().u8string());
        if (!isSupportedAudioExt(ext)) continue;
        tracks_.push_back(probeFile(it->path().u8string()));
    }

    std::sort(tracks_.begin(), tracks_.end(), [](const Track& a, const Track& b) {
        if (a.album != b.album) return a.album < b.album;
        return a.title < b.title;
    });
}

std::vector<Playlist> LocalMusicSource::explorePlaylists() {
    if (!scanned_) rescan();
    std::vector<Playlist> result;

    Playlist all;
    all.source = SourceId::Local;
    all.kind = CollectionKind::LocalFolder;
    all.id = "local:all";
    all.name = "全部本地音乐";
    all.description = rootDir_;
    all.trackCount = tracks_.size();
    all.tracks = tracks_;
    if (!tracks_.empty()) all.coverUrl = tracks_.front().coverUrl;
    result.push_back(std::move(all));

    // Group by folder/album
    std::map<std::string, Playlist> folders;
    for (const auto& t : tracks_) {
        std::string key = t.album.empty() ? "未分类" : t.album;
        auto& pl = folders[key];
        if (pl.id.empty()) {
            pl.source = SourceId::Local;
            pl.kind = CollectionKind::LocalFolder;
            pl.id = "local:album:" + key;
            pl.name = key;
            pl.coverUrl = t.coverUrl;
        }
        pl.tracks.push_back(t);
        pl.trackCount = pl.tracks.size();
    }
    for (auto& [k, pl] : folders) {
        result.push_back(std::move(pl));
    }
    return result;
}

std::vector<Track> LocalMusicSource::searchTracks(const std::string& keyword, int limit) {
    if (!scanned_) rescan();
    std::vector<Track> out;
    std::string needle = toLowerCopy(keyword);
    if (needle.empty()) return out;

    for (const auto& t : tracks_) {
        if (toLowerCopy(t.title).find(needle) != std::string::npos ||
            toLowerCopy(t.artist).find(needle) != std::string::npos ||
            toLowerCopy(t.album).find(needle) != std::string::npos) {
            out.push_back(t);
            if (static_cast<int>(out.size()) >= limit) break;
        }
    }
    return out;
}

std::optional<Playlist> LocalMusicSource::getPlaylistDetail(const std::string& playlistId) {
    auto lists = explorePlaylists();
    for (auto& pl : lists) {
        if (pl.id == playlistId) return pl;
    }
    return std::nullopt;
}

StreamInfo LocalMusicSource::resolveStream(const Track& track, AudioQuality /*preferred*/) {
    StreamInfo info;
    info.url = track.localPath;
    fs::path p(track.localPath);
    std::string ext = toLowerCopy(p.extension().u8string());
    if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
    info.format = ext;
    info.actualQuality = (ext == "flac" || ext == "wav" || ext == "alac")
        ? AudioQuality::Lossless
        : AudioQuality::ExHigh;
    return info;
}

std::optional<LyricDocument> LocalMusicSource::fetchLyrics(const Track& track) {
    if (track.localPath.empty()) return std::nullopt;
    fs::path audioPath(track.localPath);
    std::error_code ec;

    // 1. Check sidecar lyric files by Folia's richness priority (.ttml > .yrc > .qrc > .lrc)
    const char* exts[] = {".ttml", ".yrc", ".qrc", ".lrc"};
    for (const char* ext : exts) {
        fs::path sidecar = audioPath;
        sidecar.replace_extension(ext);
        if (fs::exists(sidecar, ec)) {
            std::string txt = readTextFile(sidecar);
            if (!txt.empty()) {
                auto doc = LyricParser::parseAuto(txt, "", "", std::string("本地 ") + ext);
                if (!doc.lines.empty()) return doc;
            }
        }
    }

#if defined(FOLIANX_HAS_FFMPEG)
    // 2. Check embedded audio tags (LYRICS / lyrics / unsyncedlyrics)
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, track.localPath.c_str(), nullptr, nullptr) == 0 && fmt) {
        if (fmt->metadata) {
            AVDictionaryEntry* e = nullptr;
            while ((e = av_dict_get(fmt->metadata, "", e, AV_DICT_IGNORE_SUFFIX)) != nullptr) {
                std::string k = toLowerCopy(e->key ? e->key : "");
                if ((k.find("lyric") != std::string::npos || k == "uslt") && e->value && *e->value) {
                    auto doc = LyricParser::parseAuto(e->value, "", "", "内嵌歌词");
                    avformat_close_input(&fmt);
                    if (!doc.lines.empty()) return doc;
                    return std::nullopt;
                }
            }
        }
        avformat_close_input(&fmt);
    }
#endif
    return std::nullopt;
}

std::vector<std::uint8_t> LocalMusicSource::extractEmbeddedCover(const std::string& filePath) {
    std::vector<std::uint8_t> bytes;
#if defined(FOLIANX_HAS_FFMPEG)
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, filePath.c_str(), nullptr, nullptr) == 0 && fmt) {
        for (unsigned int i = 0; i < fmt->nb_streams; ++i) {
            AVStream* st = fmt->streams[i];
            if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) && st->attached_pic.data && st->attached_pic.size > 0) {
                bytes.assign(st->attached_pic.data, st->attached_pic.data + st->attached_pic.size);
                break;
            }
        }
        avformat_close_input(&fmt);
    }
#else
    (void)filePath;
#endif
    return bytes;
}

} // namespace folia
