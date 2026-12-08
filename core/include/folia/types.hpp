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
    bool authExpired = false;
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

// Folia signature visualizer styles aligned 1:1 with chthollyphile/folia-major
// (Classic keeps our signature left-cover + right-scrolling layout as requested;
//  all other modes align with upstream folia-major naming and visual identity.)
enum class VisualizerStyle {
    Classic  = 0,  // 经典：左侧封面频谱 + 右侧弹簧逐字扫光
    Fume     = 1,  // 浮名：整首杂志排版 + 弹簧相机运镜 + 金色印章落印 + 建筑线框
    Lumiere  = 2,  // 绘光：多束体积光 × FBM 丁达尔烟雾着色器 + 10套光学灯架 + 星雨/星爆 + 真Bloom
    Partita  = 3,  // 云阶：CJK 语义分栏 + GlowWord 三态弹簧/副歌涟漪 + L型建筑引导线
    Cadenza  = 4,  // 心象：碰撞避让碎片星丛 + 30%/70% 精确发光包络 + 10Hz 脉冲 + 轨道环
    Pendolo  = 5,  // 时计：全机械制表齿轮游丝 + 欠阻尼顿挫 + 逐字扫光 + 实时鼓点「仿真鼓面」
    Tilt     = 6,  // 倾诉：1~4行概率排版 + 真斜体错落律动大字 + 字符脉冲高亮
    Cappella = 7,  // 群唱：多角色卡通头像 + 反应贴纸 + 弹性聊天气泡 + 逐字打字显现
    Hanabi   = 8,  // 花火：日系烟花升空绽放 + 甩镜上升转场 + 胶片/蕾丝/贴纸拼贴 + 副歌全屏真Bloom
    Metaphor = 9,  // 隐喻：两遍 GLSL 墨场/半调网点/砂纸显影 + 融球对撞 + 科学线稿 + 反相切镜
    Claddagh = 10, // 回环：3D 倾斜透视椭圆歌词光环 + 逐字沿环流动 + 焦深缩放与音频闪光
    Monet    = 11, // 莫奈：印象派双栏艺术海报 + 竖向流光词轨 + 浮动封面画框 + 飘浮意象装饰
    Still    = 12, // 静止：极简低功耗纯享阅读舞台（关闭复杂着色器背景，专注三行排版）
    Sonnet   = 13, // 商籁：现代杂志海报 MG PV + 镜头桶形畸变与 RGB 色散 + 重拍撕裂推镜
    Tempera  = 14, // 凝彩：多族网点色块拼贴构图 + 粗野主义巨构 + 逐词反色对比 + 鼓点墨染
    Diorama  = 15, // 镜台：3D 透视水镜空间 + 悬浮歌词倒影 + 粒子走廊 + 节拍水镜涟漪与跳字
    Nebbia   = 16, // 雾笺：雨夜起雾车窗 / 梦海水母 + 物理凝露水珠 + 双聚光灯擦雾显字
    Machi    = 17, // 町景：微缩深夜街景（便利店/加油站/赛博巷）+ 湿路霓虹倒影 + 雨雪粒子
    Count    = 18,
};

constexpr int kVisualizerStyleCount = static_cast<int>(VisualizerStyle::Count);

inline const char* visualizerStyleName(VisualizerStyle style) {
    switch (style) {
        case VisualizerStyle::Classic:  return "经典 · Classic";
        case VisualizerStyle::Fume:     return "浮名 · Fume";
        case VisualizerStyle::Lumiere:  return "绘光 · Lumiere";
        case VisualizerStyle::Partita:  return "云阶 · Partita";
        case VisualizerStyle::Cadenza:  return "心象 · Cadenza";
        case VisualizerStyle::Pendolo:  return "时计 · Pendolo";
        case VisualizerStyle::Tilt:     return "倾诉 · Tilt";
        case VisualizerStyle::Cappella: return "群唱 · Cappella";
        case VisualizerStyle::Hanabi:   return "花火 · Hanabi";
        case VisualizerStyle::Metaphor: return "隐喻 · Metaphor";
        case VisualizerStyle::Claddagh: return "回环 · Claddagh";
        case VisualizerStyle::Monet:    return "莫奈 · Monet";
        case VisualizerStyle::Still:    return "静止 · Still";
        case VisualizerStyle::Sonnet:   return "商籁 · Sonnet";
        case VisualizerStyle::Tempera:  return "凝彩 · Tempera";
        case VisualizerStyle::Diorama:  return "镜台 · Diorama";
        case VisualizerStyle::Nebbia:   return "雾笺 · Nebbia";
        case VisualizerStyle::Machi:    return "町景 · Machi";
        case VisualizerStyle::Count:    break;
    }
    return "经典 · Classic";
}

enum class BackgroundStyle {
    Fluid  = 0, // 通用：封面软焦流体 + 几何漂移 (upstream common)
    Latent = 1, // 隐现：MeshGradient 流带 + 4x4 Bayer Dithering + 拍点脉动 (upstream latent)
    Monet  = 2, // 莫奈：封面油画水洗 + 竖向画布纹理 + 缓慢缩放漂移 (upstream monet)
    Nomand = 3, // 漫游：5种可选纸面滤镜（长虹玻璃/像素抖动/艺术纸/六角网点/镜头畸变）(upstream nomand)
    Sora   = 4, // 空：深空天幕 + GPU 150颗独立闪烁星空粒子 (upstream sora)
    Custom = 5, // 自定义：本地 SD 卡壁纸/图片背景 + 柔和可读性渐变遮罩 (Switch-native upstream url)
    Count  = 6,
};

constexpr int kBackgroundStyleCount = static_cast<int>(BackgroundStyle::Count);

inline const char* backgroundStyleName(BackgroundStyle style) {
    switch (style) {
        case BackgroundStyle::Fluid:  return "通用 · Common";
        case BackgroundStyle::Latent: return "隐现 · Latent";
        case BackgroundStyle::Monet:  return "莫奈 · Monet";
        case BackgroundStyle::Nomand: return "漫游 · Nomand";
        case BackgroundStyle::Sora:   return "空 · Sora";
        case BackgroundStyle::Custom: return "自定义 · Custom";
        case BackgroundStyle::Count:  break;
    }
    return "通用 · Common";
}

// Upstream @paper-design/shaders 5 selectable Nomand background filters
// (chthollyphile/folia-major backgrounds/nomand/NomandBackgroundLayer.tsx)
enum class NomandEffect : std::uint8_t {
    FlutedGlass    = 0, // 长虹纹理玻璃（垂直棱镜折射 + 高光棱边）
    Dithering      = 1, // 像素抖动（4x4 有序 Bayer 矩阵 + 色阶量化）
    PaperTexture   = 2, // 艺术纸纤维（纸张肌理 + 微浮雕对比）
    HalftoneDots   = 3, // 六角半调网点（六边形网点阵 + 微颗粒）
    LensDistortion = 4, // 镜头畸变色散（桶形曲率 + 边缘 RGB 色散）
    Count          = 5,
};

constexpr int kNomandEffectCount = static_cast<int>(NomandEffect::Count);

inline const char* nomandEffectName(NomandEffect fx) {
    switch (fx) {
        case NomandEffect::FlutedGlass:    return "长虹玻璃 · Fluted";
        case NomandEffect::Dithering:      return "像素抖动 · Dither";
        case NomandEffect::PaperTexture:   return "艺术纸纹 · Paper";
        case NomandEffect::HalftoneDots:   return "六角网点 · Halftone";
        case NomandEffect::LensDistortion: return "镜头畸变 · Lens";
        case NomandEffect::Count:          break;
    }
    return "长虹玻璃 · Fluted";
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
    float bass = 0.0f;           // [0..1] 20-250 Hz
    float mid = 0.0f;            // [0..1] 250-2000 Hz
    float treble = 0.0f;         // [0..1] 2000-16000 Hz
    float peakPower = 0.0f;      // [0..1] overall smoothed amplitude
    float kickEnergy = 0.0f;     // [0..1] real-time kick drum transient envelope
    float snareEnergy = 0.0f;    // [0..1] real-time snare crack transient envelope
    float hihatEnergy = 0.0f;    // [0..1] real-time hi-hat shimmer transient envelope
    float beatImpact = 0.0f;     // [0..1] real-time musical beat punch envelope
    float downbeatImpact = 0.0f; // [0..1] strong bar-1 downbeat accent envelope
    float vocalEnergy = 0.0f;    // [0..1] 350-3000 Hz vocal formant presence envelope
    float bpm = 120.0f;          // Phase-locked estimated musical tempo [68..180]
    float beatPhase = 0.0f;      // [0..1) continuous phase-locked quarter-note clock
    std::uint8_t barBeatIndex = 0; // [0..3] current beat position inside 4/4 bar
    std::uint32_t beatCount = 0; // monotonic detected beat index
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
