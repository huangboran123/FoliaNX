#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace folia {

enum class SourceId {
    Local,
    Netease,
    QQ,
    Navidrome,
};

inline const char* sourceIdKey(SourceId id) {
    switch (id) {
        case SourceId::Local:     return "local";
        case SourceId::Netease:   return "netease";
        case SourceId::QQ:        return "qq";
        case SourceId::Navidrome: return "navidrome";
    }
    return "local";
}

inline const char* sourceDisplayName(SourceId id) {
    switch (id) {
        case SourceId::Local:     return "本地曲库";
        case SourceId::Netease:   return "网易云音乐";
        case SourceId::QQ:        return "QQ 音乐";
        case SourceId::Navidrome: return "Navidrome";
    }
    return "未知音源";
}

enum class AudioQuality {
    Standard, // ~128 kbps
    Higher,   // ~192 kbps
    ExHigh,   // ~320 kbps
    Lossless, // FLAC
    HiRes,    // Hi-Res FLAC
};

inline const char* audioQualityLabel(AudioQuality q) {
    switch (q) {
        case AudioQuality::Standard: return "标准";
        case AudioQuality::Higher:   return "较高";
        case AudioQuality::ExHigh:   return "极高";
        case AudioQuality::Lossless: return "无损";
        case AudioQuality::HiRes:    return "Hi-Res";
    }
    return "极高";
}

struct Track {
    SourceId source = SourceId::Local;
    std::string id;          // Platform song ID or local file path
    std::string title;
    std::string artist;
    std::string album;
    std::string coverUrl;    // HTTPS URL or "local://<path>"
    std::string localPath;   // Non-empty for local SD files
    std::string extraMid;    // QQ songmid or Navidrome suffix
    std::string mediaMid;    // QQ file.media_mid (for 2-segment playback filenames & RS02 preview)
    double durationSec = 0.0;
    bool playable = true;
    bool isVip = false;
};

enum class CollectionKind {
    Playlist,
    Liked,
    OwnedPlaylist,
    CollectedPlaylist,
    Album,
    DailyRecommend,
    Chart,
    LocalFolder,
};

inline const char* collectionKindLabel(CollectionKind k) {
    switch (k) {
        case CollectionKind::Liked:             return "我喜欢";
        case CollectionKind::OwnedPlaylist:     return "自建歌单";
        case CollectionKind::CollectedPlaylist: return "收藏歌单";
        case CollectionKind::Album:             return "收藏专辑";
        case CollectionKind::DailyRecommend:    return "每日推荐";
        case CollectionKind::Chart:             return "官方榜单";
        case CollectionKind::LocalFolder:       return "本地目录";
        case CollectionKind::Playlist:          return "歌单";
    }
    return "歌单";
}

struct Playlist {
    SourceId source = SourceId::Local;
    CollectionKind kind = CollectionKind::Playlist;
    std::string id;
    std::string name;
    std::string description;
    std::string coverUrl;
    std::string creator;
    std::size_t trackCount = 0;
    int dirId = 0;       // QQ owned dirId (201 = 我喜欢, 1..199 = 自建歌单)
    bool isOwned = false;
    bool isLiked = false;
    std::vector<Track> tracks;
};

struct StreamInfo {
    std::string url;
    std::string format;      // mp3, flac, m4a, ogg, wav
    int bitrateKbps = 0;
    AudioQuality actualQuality = AudioQuality::Standard;
    std::vector<std::pair<std::string, std::string>> headers;
    bool isTrial = false;
    std::string error;
};

struct AccountProfile {
    SourceId source = SourceId::Netease;
    bool loggedIn = false;
    std::string userId;
    std::string nickname;
    std::string avatarUrl;
    std::string statusText;
    int vipType = 0;
};

enum class QrLoginStatus {
    WaitingScan,
    WaitingConfirm,
    Authorized,
    Expired,
    Error,
};

enum class QrLoginProvider {
    None,
    Netease,
    QqMobile,
    QqWechat,
};

struct QrLoginSession {
    QrLoginProvider provider = QrLoginProvider::None;
    std::string key;
    std::string qrUrl;
    std::vector<std::uint8_t> qrImageBytes; // Raw PNG/JPEG QR image when provided directly by server
    QrLoginStatus status = QrLoginStatus::WaitingScan;
    std::string message;
    std::string cookie;
    std::string nickname;
};

struct LyricWord {
    std::string text;
    double startSec = 0.0;
    double endSec = 0.0;
    bool endsWithSpace = false;
};

struct LyricLine {
    double startSec = 0.0;
    double endSec = 0.0;
    std::string text;
    std::string translation;
    std::string romanization;
    std::vector<LyricWord> words;
    std::string agentId;     // "v1" (left/lead), "v2" (right/duet)
    bool isBackground = false;
    bool isDuetRight = false;
    bool hasWordTiming = false;
};

struct LyricDocument {
    std::string sourceLabel; // e.g. "YRC", "AMLL TTML", "LRC", "内嵌歌词"
    std::vector<LyricLine> lines;
    bool isInstrumental = false;
    bool hasWordTiming = false;
    bool hasTranslation = false;
    bool hasRomanization = false;
    int defaultOffsetMs = 0;
};

struct LyricQueryState {
    int activeIndex = -1;
    int activeWordIndex = -1;
    float activeWordProgress = 0.0f; // [0..1]
    float activeLineProgress = 0.0f; // [0..1]
    bool inInstrumentalGap = false;
    float gapProgress = 0.0f;
};

struct RgbColor {
    float r = 0.0f; // [0..1]
    float g = 0.0f;
    float b = 0.0f;
};

struct ThemePalette {
    RgbColor backdrop{0.055f, 0.068f, 0.105f};
    RgbColor orbPrimary{0.18f, 0.28f, 0.56f};
    RgbColor orbSecondary{0.42f, 0.20f, 0.48f};
    RgbColor orbHighlight{0.68f, 0.56f, 0.88f};
    RgbColor accent{0.74f, 0.64f, 0.96f};
    RgbColor textPrimary{0.96f, 0.97f, 0.99f};
    RgbColor textSecondary{0.72f, 0.76f, 0.84f};
    bool isDaylight = false;
};

// Folia signature visualizer styles faithfully ported from chthollyphile/folia-major
enum class VisualizerStyle {
    Classic = 0, // 经典：左侧封面频谱 + 右侧弹簧逐字扫光
    Fume    = 1, // 浮名：建筑线框 + 背景词墙 + 相机追踪大衬线 + 金色印章
    Lumiere = 2, // 流光：几何浮影 + 波浪动态字形 + 逐字暖金光晕绽放
    Partita = 3, // 云阶：交错分段乐章 + 十字建筑引导线 + 焦点放大辉光
    Cadenza = 4, // 华彩：二维星丛散落字形 + 暖金圆环光晕
    Pendolo = 5, // 摆轮：全机械制表齿轮游丝表盘 + 放射弧形歌词轮盘
    Tilt    = 6, // 倾城：斜体亮蓝错落律动大字 + 极简双层排版
    Cappella= 7, // 清唱：左右交替聊天气泡 + 头像 + 逐字打字显现
    Count   = 8,
};

constexpr int kVisualizerStyleCount = static_cast<int>(VisualizerStyle::Count);

inline const char* visualizerStyleName(VisualizerStyle style) {
    switch (style) {
        case VisualizerStyle::Classic:  return "经典 · Classic";
        case VisualizerStyle::Fume:     return "浮名 · Fume";
        case VisualizerStyle::Lumiere:  return "流光 · Lumiere";
        case VisualizerStyle::Partita:  return "云阶 · Partita";
        case VisualizerStyle::Cadenza:  return "华彩 · Cadenza";
        case VisualizerStyle::Pendolo:  return "摆轮 · Pendolo";
        case VisualizerStyle::Tilt:     return "倾城 · Tilt";
        case VisualizerStyle::Cappella: return "清唱 · Cappella";
        case VisualizerStyle::Count:    break;
    }
    return "经典 · Classic";
}

enum class BackgroundStyle {
    Fluid  = 0, // 流体多色球渐变
    Latent = 1, // 几何浮影（Folia 默认背景）
    Monet  = 2, // 莫奈柔雾漂移
    Sora   = 3, // 星空夜幕
    Count  = 4,
};

constexpr int kBackgroundStyleCount = static_cast<int>(BackgroundStyle::Count);

inline const char* backgroundStyleName(BackgroundStyle style) {
    switch (style) {
        case BackgroundStyle::Fluid:  return "Fluid 流体";
        case BackgroundStyle::Latent: return "Latent 几何浮影";
        case BackgroundStyle::Monet:  return "Monet 莫奈柔雾";
        case BackgroundStyle::Sora:   return "Sora 星空夜幕";
        case BackgroundStyle::Count:  break;
    }
    return "Fluid 流体";
}

// Folia UnifiedPanel tabs (matching src/components/UnifiedPanel.tsx)
enum class PanelTab {
    Cover,
    Controls,
    Queue,
    Lyrics,
    Account,
};

enum class LoopMode {
    All,
    One,
    Shuffle,
};

enum class AppSurface {
    Home,
    Stage,
};

// Folia 2-tier Home Navigation (matching src/library/core/home/homeSources.ts)
enum class HomeGroup {
    Online,    // Active online provider (NetEase / QQ Music)
    Local,     // Local SD library (sdmc:/music)
    Navidrome, // Navidrome / OpenSubsonic self-hosted library
    Settings,  // Multi-platform Account & Settings Center
};

enum class OnlineSubTab {
    Playlists, // 歌单（我喜欢 / 自建 / 收藏）
    Recommend, // 推荐（每日推荐 / 榜单 / 精选歌单）
    Albums,    // 专辑（用户收藏专辑）
    Search,    // 搜索结果
};

struct AudioBands {
    static constexpr std::size_t kSpectrumBins = 32;
    std::array<float, kSpectrumBins> bins{};
    float bass = 0.0f;       // [0..1] 20-250 Hz
    float mid = 0.0f;        // [0..1] 250-2000 Hz
    float treble = 0.0f;     // [0..1] 2000-16000 Hz
    float peakPower = 0.0f;  // [0..1] overall smoothed amplitude
};

struct DspParams {
    float volume = 0.85f;            // [0..1]
    float vinylNoise = 0.0f;         // [0..1] Folia 复古黑胶底噪
    float tapeWow = 0.0f;            // [0..1] Folia 磁带抖动
    float reverbMix = 0.0f;          // [0..1] 大堂轻量混响
    float crossfadeSec = 1.5f;       // [0..6] 无缝淡入淡出时长
    bool eqEnabled = false;
    std::array<float, 10> eqBandsDb{}; // 31,62,125,250,500,1k,2k,4k,8k,16k Hz [-12..+12 dB]
};

} // namespace folia
