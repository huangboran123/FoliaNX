#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace folia {

constexpr const char* kBgServiceName = "folia:bg";
constexpr std::uint64_t kBgTitleId = 0x42000000000F011AULL;
constexpr std::uint32_t kBgIpcVersion = 6;

// Compact 48x48 RGBA8888 album cover thumbnail transferred to FoliaNX.ovl on track change (9,216 bytes)
constexpr std::uint32_t kBgCoverDim = 48;
constexpr std::size_t kBgCoverBytes = static_cast<std::size_t>(kBgCoverDim) * kBgCoverDim * 4;

enum class BgPlayState : std::uint8_t {
    Idle = 0,
    Loading = 1,
    Playing = 2,
    Paused = 3,
    Error = 4,
};

enum class BgLoopMode : std::uint8_t {
    All = 0,
    One = 1,
    Shuffle = 2,
};

enum class BgLyricPosition : std::uint8_t {
    Hidden = 0,
    Top = 1,
    Bottom = 2,
};

inline const char* bgLyricPositionLabel(BgLyricPosition pos) {
    switch (pos) {
        case BgLyricPosition::Top:    return "顶部";
        case BgLyricPosition::Bottom: return "底部";
        case BgLyricPosition::Hidden:
        default:                      return "隐藏";
    }
}

enum class BgNetState : std::uint8_t {
    Idle = 0,
    ResolvingUrl = 1,
    Connecting = 2,
    Buffering = 3,
    Streaming = 4,
    Reconnecting = 5,
    RefreshingUrl = 6,
    CachedLocal = 7,
    LocalFile = 8,
    NetError = 9,   // Genuine network transport failure (timeout, connection reset, 5xx, 4xx non-auth)
    StreamError = 10, // Non-network failure: codec unsupported, copyright/VIP restriction, auth expired, decode failure
};

inline const char* bgNetStateLabel(BgNetState st) {
    switch (st) {
        case BgNetState::ResolvingUrl:  return "解析音源中";
        case BgNetState::Connecting:    return "连接服务器";
        case BgNetState::Buffering:     return "网络缓冲中";
        case BgNetState::Streaming:     return "在线流畅";
        case BgNetState::Reconnecting:  return "断线重连中";
        case BgNetState::RefreshingUrl: return "刷新音源链接";
        case BgNetState::CachedLocal:   return "缓存直播";
        case BgNetState::LocalFile:     return "本地直读";
        case BgNetState::NetError:      return "网络异常";
        case BgNetState::StreamError:   return "音源/格式异常";
        case BgNetState::Idle:
        default:                        return "空闲";
    }
}

// Coarse classification of BgStatus.statusMessage so UI can label non-network errors precisely
// without parsing Chinese prose. Values are stable across IPC v6.
enum class BgErrorKind : std::uint8_t {
    None = 0,
    Network = 1,        // Timeout / connection failure / 5xx
    UrlExpired = 2,     // CDN 401/403/410, direct link expired
    UnsupportedCodec = 3, // Container/codec not supported by decoder
    DecodeFailed = 4,   // Corrupt data / decoder init failure
    AccessDenied = 5,   // VIP / copyright / region restricted
    AuthExpired = 6,    // Login token expired
    NotFound = 7,       // Empty/missing source or file
    Unknown = 8,
};

inline const char* bgErrorKindLabel(BgErrorKind k) {
    switch (k) {
        case BgErrorKind::Network:          return "网络异常";
        case BgErrorKind::UrlExpired:       return "直链已过期";
        case BgErrorKind::UnsupportedCodec: return "音频格式不支持";
        case BgErrorKind::DecodeFailed:     return "音频解码失败";
        case BgErrorKind::AccessDenied:     return "需要会员或无版权";
        case BgErrorKind::AuthExpired:      return "登录已过期";
        case BgErrorKind::NotFound:         return "音频不可用";
        case BgErrorKind::Unknown:
        case BgErrorKind::None:
        default:                            return "播放失败";
    }
}

// True for causes where a blind "press A to retry" is pointless (same URL/format will fail again).
inline bool bgErrorKindIsTerminal(BgErrorKind k) {
    return k == BgErrorKind::UnsupportedCodec || k == BgErrorKind::AccessDenied ||
           k == BgErrorKind::AuthExpired || k == BgErrorKind::NotFound;
}

// Heuristic classification of a human-readable source error message into a BgErrorKind.
inline BgErrorKind bgClassifyErrorText(const std::string& err) {
    if (err.find("过期") != std::string::npos || err.find("重新扫码") != std::string::npos) {
        return BgErrorKind::AuthExpired;
    }
    if (err.find("版权") != std::string::npos || err.find("会员") != std::string::npos ||
        err.find("VIP") != std::string::npos || err.find("绿钻") != std::string::npos ||
        err.find("受限") != std::string::npos || err.find("试听") != std::string::npos) {
        return BgErrorKind::AccessDenied;
    }
    if (err.find("格式") != std::string::npos || err.find("不支持") != std::string::npos ||
        err.find("解码器") != std::string::npos) {
        return BgErrorKind::UnsupportedCodec;
    }
    if (err.find("超时") != std::string::npos || err.find("连接") != std::string::npos ||
        err.find("网络") != std::string::npos || err.find("断点") != std::string::npos) {
        return BgErrorKind::Network;
    }
    if (err.find("直链") != std::string::npos) {
        return BgErrorKind::UrlExpired;
    }
    if (err.find("未找到") != std::string::npos || err.find("无法打开") != std::string::npos ||
        err.find("为空") != std::string::npos) {
        return BgErrorKind::NotFound;
    }
    return BgErrorKind::Unknown;
}

enum class BgCmdId : std::uint32_t {
    GetApiVersion          = 0,
    GetStatus              = 1,
    SetQueueJson           = 2,
    PlayPause              = 3,
    SetPaused              = 4,
    Stop                   = 5,
    NextTrack              = 6,
    PrevTrack              = 7,
    PlayIndex              = 8,
    SeekSeconds            = 9,
    SetMusicVolume         = 10,
    SetGameVolume          = 11,
    SetLoopMode            = 12,
    SetLyricPosition       = 13,
    SetAudioQuality        = 14,
    SetLyricOffsetMs       = 15,
    ReloadVault            = 16,
    LoadLocalLibraryAndPlay = 17,
    GetQueueJson           = 18,
    QuitService            = 19,
    GetCoverArt            = 20,
    SetCacheLimitMb        = 21,
    ClearAudioCache        = 22,
};

// Fixed-size POD status payload shared across folia-sys, FoliaNX.ovl, and FoliaNX.nro.
struct BgStatus {
    std::uint32_t version = kBgIpcVersion;
    std::uint32_t queueRevision = 0;
    std::uint32_t coverRevision = 0;

    std::uint8_t playState = 0;          // BgPlayState
    std::uint8_t loopMode = 0;           // BgLoopMode
    std::uint8_t sourceId = 0;           // SourceId (0=Local,1=Netease,2=QQ,3=Navidrome)
    std::uint8_t audioQuality = 2;       // AudioQuality
    std::uint8_t gameAudioAvailable = 0; // 1 if aud:a game volume control succeeded
    std::uint8_t isTrial = 0;
    std::uint8_t hasCoverArt = 0;        // 1 if 48x48 RGBA cover thumbnail is ready via GetCoverArt
    std::uint8_t accentR = 0;            // Dominant cover accent RGB (0..255) for overlay progress/play UI
    std::uint8_t accentG = 0;
    std::uint8_t accentB = 0;
    std::uint8_t accentSubR = 0;         // Secondary cover highlight RGB (0..255) for rings/glows
    std::uint8_t accentSubG = 0;
    std::uint8_t accentSubB = 0;
    std::uint8_t netState = 0;           // BgNetState
    std::uint8_t errorKind = 0;          // BgErrorKind: coarse cause of last failure (IPC v6)
    std::uint8_t bufferPercent = 0;      // 0..100 live prefetch fill %
    std::uint8_t retryCount = 0;         // Active reconnect/recovery attempt count

    std::uint16_t netSpeedKBps = 0;      // Live rolling download throughput (KB/s)
    std::uint16_t cacheLimitMb = 512;    // Configured disk cache cap in MiB (0 = off)
    std::uint16_t cacheUsedMb = 0;       // Current disk cache used in MiB
    std::uint16_t cacheTrackCount = 0;   // Number of complete cached tracks

    std::int32_t queueIndex = -1;
    std::int32_t queueCount = 0;
    std::int32_t bitrateKbps = 0;
    std::int32_t lyricOffsetMs = 0;

    double positionSec = 0.0;
    double durationSec = 0.0;

    float musicVolume = 0.85f;
    float gameVolume = 1.0f;
    float bassEnergy = 0.0f;
    float midEnergy = 0.0f;
    float highEnergy = 0.0f;
    float rmsEnergy = 0.0f;
    float kickEnergy = 0.0f;
    float snareEnergy = 0.0f;
    float hihatEnergy = 0.0f;
    float beatImpact = 0.0f;
    float downbeatImpact = 0.0f;
    std::uint32_t beatCount = 0;

    char trackId[128]{};
    char title[192]{};
    char artist[192]{};
    char album[128]{};
    char coverUrl[256]{};
    char statusMessage[160]{};
};

static_assert(std::is_trivially_copyable_v<BgStatus>, "BgStatus must be trivially copyable for Switch IPC");

inline void bgCopyStr(char* dst, std::size_t dstSize, const std::string& src) {
    if (!dst || dstSize == 0) return;
    const std::size_t n = (src.size() < dstSize - 1) ? src.size() : (dstSize - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// Lightweight Switch CMIF client for both FoliaNX.nro and FoliaNX.ovl.
class BgIpcClient {
public:
    BgIpcClient() = default;
    ~BgIpcClient() { disconnect(); }

    BgIpcClient(const BgIpcClient&) = delete;
    BgIpcClient& operator=(const BgIpcClient&) = delete;

    bool connect() {
#if defined(__SWITCH__)
        if (connected_) return true;
        if (R_FAILED(smInitialize())) {
            return false;
        }
        bool running = false;
        if (R_SUCCEEDED(pmdmntInitialize())) {
            u64 pid = 0;
            running = R_SUCCEEDED(pmdmntGetProcessId(&pid, kBgTitleId)) && pid != 0;
            pmdmntExit();
        }
        if (!running) {
            smExit();
            return false;
        }
        Result rc = smGetService(&srv_, kBgServiceName);
        smExit();
        if (R_FAILED(rc)) {
            return false;
        }
        std::uint32_t ver = 0;
        rc = serviceDispatchOut(&srv_, static_cast<std::uint32_t>(BgCmdId::GetApiVersion), ver);
        if (R_FAILED(rc) || ver != kBgIpcVersion) {
            serviceClose(&srv_);
            return false;
        }
        connected_ = true;
        return true;
#else
        return false;
#endif
    }

    void disconnect() {
#if defined(__SWITCH__)
        if (connected_) {
            serviceClose(&srv_);
            connected_ = false;
        }
#endif
    }

    bool isConnected() const { return connected_; }

    static bool isSysmoduleRunning() {
#if defined(__SWITCH__)
        if (R_FAILED(smInitialize())) {
            return false;
        }
        bool running = false;
        if (R_SUCCEEDED(pmdmntInitialize())) {
            u64 pid = 0;
            running = R_SUCCEEDED(pmdmntGetProcessId(&pid, kBgTitleId)) && pid != 0;
            pmdmntExit();
        }
        smExit();
        return running;
#else
        return false;
#endif
    }

    bool getStatus(BgStatus& out) {
#if defined(__SWITCH__)
        if (!connected_) return false;
        Result rc = serviceDispatch(&srv_, static_cast<std::uint32_t>(BgCmdId::GetStatus),
            .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
            .buffers = { { &out, sizeof(BgStatus) } },
        );
        if (R_FAILED(rc)) {
            handleTransportError(rc);
            return false;
        }
        return true;
#else
        (void)out;
        return false;
#endif
    }

    bool setQueueJson(
        const std::string& jsonUtf8,
        std::uint32_t startIndex,
        bool autoPlay,
        double startPositionSec = 0.0,
        std::uint32_t* outQueueRev = nullptr) {
#if defined(__SWITCH__)
        if (!connected_ || jsonUtf8.empty()) return false;
        const struct {
            std::uint32_t startIndex;
            std::uint32_t autoPlay;
            double startPositionSec;
        } in = { startIndex, autoPlay ? 1u : 0u, startPositionSec > 0.0 ? startPositionSec : 0.0 };
        std::uint32_t revOut = 0;
        Result rc = serviceDispatchInOut(&srv_, static_cast<std::uint32_t>(BgCmdId::SetQueueJson), in, revOut,
            .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
            .buffers = { { jsonUtf8.data(), jsonUtf8.size() } },
        );
        if (R_FAILED(rc)) {
            handleTransportError(rc);
            return false;
        }
        if (outQueueRev) *outQueueRev = revOut;
        return true;
#else
        (void)jsonUtf8; (void)startIndex; (void)autoPlay; (void)startPositionSec; (void)outQueueRev;
        return false;
#endif
    }

    bool getQueueJson(std::string& outJson, std::size_t maxBytes = 256 * 1024) {
#if defined(__SWITCH__)
        if (!connected_) return false;
        std::string buf(maxBytes, '\0');
        std::uint32_t written = 0;
        Result rc = serviceDispatchOut(&srv_, static_cast<std::uint32_t>(BgCmdId::GetQueueJson), written,
            .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
            .buffers = { { buf.data(), buf.size() } },
        );
        if (R_FAILED(rc)) {
            handleTransportError(rc);
            return false;
        }
        if (written > buf.size()) written = static_cast<std::uint32_t>(buf.size());
        buf.resize(written);
        outJson = std::move(buf);
        return true;
#else
        (void)outJson; (void)maxBytes;
        return false;
#endif
    }

    bool getCoverArt(std::uint8_t* dstRgba, std::size_t dstSize, std::uint32_t& outRev, bool& outHasCover) {
        outRev = 0;
        outHasCover = false;
#if defined(__SWITCH__)
        if (!connected_ || !dstRgba || dstSize < kBgCoverBytes) return false;
        struct {
            std::uint32_t rev;
            std::uint32_t hasCover;
        } out{};
        Result rc = serviceDispatchOut(&srv_, static_cast<std::uint32_t>(BgCmdId::GetCoverArt), out,
            .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
            .buffers = { { dstRgba, kBgCoverBytes } },
        );
        if (R_FAILED(rc)) {
            handleTransportError(rc);
            return false;
        }
        outRev = out.rev;
        outHasCover = (out.hasCover != 0);
        return true;
#else
        (void)dstRgba; (void)dstSize;
        return false;
#endif
    }

    bool playPause() { return sendNoArg(BgCmdId::PlayPause); }
    bool stop() { return sendNoArg(BgCmdId::Stop); }
    bool nextTrack() { return sendNoArg(BgCmdId::NextTrack); }
    bool prevTrack() { return sendNoArg(BgCmdId::PrevTrack); }
    bool reloadVault() { return sendNoArg(BgCmdId::ReloadVault); }
    bool loadLocalLibraryAndPlay() { return sendNoArg(BgCmdId::LoadLocalLibraryAndPlay); }
    bool clearAudioCache() { return sendNoArg(BgCmdId::ClearAudioCache); }

    bool setPaused(bool paused) { return sendU32(BgCmdId::SetPaused, paused ? 1u : 0u); }
    bool playIndex(std::uint32_t idx) { return sendU32(BgCmdId::PlayIndex, idx); }
    bool setLoopMode(BgLoopMode m) { return sendU32(BgCmdId::SetLoopMode, static_cast<std::uint32_t>(m)); }
    bool setLyricPosition(BgLyricPosition p) { return sendU32(BgCmdId::SetLyricPosition, static_cast<std::uint32_t>(p)); }
    bool setAudioQuality(std::uint32_t q) { return sendU32(BgCmdId::SetAudioQuality, q); }
    bool setLyricOffsetMs(std::int32_t ms) { return sendU32(BgCmdId::SetLyricOffsetMs, static_cast<std::uint32_t>(ms)); }
    bool setCacheLimitMb(std::uint32_t mb) { return sendU32(BgCmdId::SetCacheLimitMb, mb); }

    bool seekSeconds(double sec) {
#if defined(__SWITCH__)
        if (!connected_) return false;
        Result rc = serviceDispatchIn(&srv_, static_cast<std::uint32_t>(BgCmdId::SeekSeconds), sec);
        if (R_FAILED(rc)) { handleTransportError(rc); return false; }
        return true;
#else
        (void)sec;
        return false;
#endif
    }

    bool setMusicVolume(float vol) { return sendFloat(BgCmdId::SetMusicVolume, vol); }
    bool setGameVolume(float vol) { return sendFloat(BgCmdId::SetGameVolume, vol); }

private:
#if defined(__SWITCH__)
    void handleTransportError(Result rc) {
        // Disconnect if server closed session (0xf601 = Kernel PortRemoteDead / 0xe401 = InvalidHandle)
        if (R_MODULE(rc) == Module_Kernel) {
            disconnect();
        }
    }
#endif

    bool sendNoArg(BgCmdId cmd) {
#if defined(__SWITCH__)
        if (!connected_) return false;
        Result rc = serviceDispatch(&srv_, static_cast<std::uint32_t>(cmd));
        if (R_FAILED(rc)) { handleTransportError(rc); return false; }
        return true;
#else
        (void)cmd;
        return false;
#endif
    }

    bool sendU32(BgCmdId cmd, std::uint32_t val) {
#if defined(__SWITCH__)
        if (!connected_) return false;
        Result rc = serviceDispatchIn(&srv_, static_cast<std::uint32_t>(cmd), val);
        if (R_FAILED(rc)) { handleTransportError(rc); return false; }
        return true;
#else
        (void)cmd; (void)val;
        return false;
#endif
    }

    bool sendFloat(BgCmdId cmd, float val) {
#if defined(__SWITCH__)
        if (!connected_) return false;
        Result rc = serviceDispatchIn(&srv_, static_cast<std::uint32_t>(cmd), val);
        if (R_FAILED(rc)) { handleTransportError(rc); return false; }
        return true;
#else
        (void)cmd; (void)val;
        return false;
#endif
    }

#if defined(__SWITCH__)
    Service srv_{};
#endif
    bool connected_ = false;
};

} // namespace folia
