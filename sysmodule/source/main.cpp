#include "folia/bg_ipc.hpp"
#include "folia/sys/bg_controller.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>

#if defined(__SWITCH__)
#include <switch.h>

extern "C" {

// Mark process as a headless Atmosphère background sysmodule (no Applet / no GUI)
u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;
// Do not auto-initialize sockets in startup; SwitchNativeHttpClient opens minimal BSD lazily on demand
u32 __nx_nv_transfermem_size = 0;

// Bounded 3.0 MiB static heap keeps folia-sys strictly safe inside Atmosphère's System memory pool
static constexpr size_t kSysHeapSize = 3 * 1024 * 1024;
alignas(0x1000) static char g_sysHeap[kSysHeapSize];

void __libnx_initheap(void) {
    extern char* fake_heap_start;
    extern char* fake_heap_end;
    fake_heap_start = g_sysHeap;
    fake_heap_end = g_sysHeap + kSysHeapSize;
}

void __appInit(void) {
    Result rc = smInitialize();
    if (R_FAILED(rc)) fatalThrow(rc);

    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysFirmwareVersion fw{};
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw))) {
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        }
        setsysExit();
    }

    rc = fsInitialize();
    if (R_FAILED(rc)) fatalThrow(rc);
    fsdevMountSdmc();

    timeInitialize();
}

void __appExit(void) {
    timeExit();
    fsdevUnmountAll();
    fsExit();
    smExit();
}

} // extern "C"

namespace {

void logMainDiag(const char* tag, const char* msg) {
    std::FILE* fp = std::fopen("sdmc:/switch/FoliaNX/sys_diag.log", "ab");
    if (!fp) return;
    std::fseek(fp, 0, SEEK_END);
    if (std::ftell(fp) > 32768) {
        std::fclose(fp);
        fp = std::fopen("sdmc:/switch/FoliaNX/sys_diag.log", "wb");
        if (!fp) return;
    }
    std::fprintf(fp, "[ipc:%s] %s\n", tag ? tag : "?", msg ? msg : "unknown");
    std::fclose(fp);
}

void writeCmifResponse(void* tls, Result rc, const void* payload = nullptr, std::size_t payloadSize = 0) {
    const u32 dataWords = static_cast<u32>((16 + sizeof(CmifOutHeader) + payloadSize + 3) / 4);
    HipcRequest resp = hipcMakeRequest(tls, HipcMetadata{
        .type             = 0,
        .num_send_statics = 0,
        .num_send_buffers = 0,
        .num_recv_buffers = 0,
        .num_exch_buffers = 0,
        .num_data_words   = dataWords,
        .num_recv_statics = 0,
        .send_pid         = 0,
        .num_copy_handles = 0,
        .num_move_handles = 0,
    });
    auto* outHdr = static_cast<CmifOutHeader*>(cmifGetAlignedDataStart(resp.data_words, tls));
    outHdr->magic = CMIF_OUT_HEADER_MAGIC;
    outHdr->version = 0;
    outHdr->result = rc;
    outHdr->token = 0;
    if (payload && payloadSize > 0) {
        std::memcpy(outHdr + 1, payload, payloadSize);
    }
}

bool dispatchIpcRequest(folia::sys::BgServiceController& ctrl, std::atomic<bool>& quitRequested) {
    void* tls = armGetTls();
    const HipcParsedRequest req = hipcParseRequest(tls);

    if (req.meta.type == CmifCommandType_Close) {
        return false; // Close session cleanly
    }

    if (req.meta.type == CmifCommandType_Control || req.meta.type == CmifCommandType_ControlWithContext) {
        auto* inHdr = static_cast<CmifInHeader*>(cmifGetAlignedDataStart(req.data.data_words, tls));
        if (inHdr->magic == CMIF_IN_HEADER_MAGIC && inHdr->command_id == 3) {
            // QueryPointerBufferSize -> 0 (all large buffers use HipcMapAlias)
            const u32 ptrSize = 0;
            writeCmifResponse(tls, 0, &ptrSize, sizeof(ptrSize));
            return true;
        }
        writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_IncompatSysVer));
        return true;
    }

    if (req.meta.type != CmifCommandType_Request && req.meta.type != CmifCommandType_RequestWithContext) {
        writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
        return true;
    }

    auto* inHdr = static_cast<CmifInHeader*>(cmifGetAlignedDataStart(req.data.data_words, tls));
    if (inHdr->magic != CMIF_IN_HEADER_MAGIC) {
        writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
        return true;
    }

    const auto cmd = static_cast<folia::BgCmdId>(inHdr->command_id);
    const auto* inRaw = reinterpret_cast<const std::uint8_t*>(inHdr + 1);

    auto readU32 = [&](std::size_t byteOffset = 0) -> std::uint32_t {
        std::uint32_t v = 0;
        std::memcpy(&v, inRaw + byteOffset, sizeof(v));
        return v;
    };
    auto readFloat = [&](std::size_t byteOffset = 0) -> float {
        float v = 0.0f;
        std::memcpy(&v, inRaw + byteOffset, sizeof(v));
        return v;
    };
    auto readDouble = [&](std::size_t byteOffset = 0) -> double {
        double v = 0.0;
        std::memcpy(&v, inRaw + byteOffset, sizeof(v));
        return v;
    };

    switch (cmd) {
        case folia::BgCmdId::GetApiVersion: {
            const std::uint32_t ver = folia::kBgIpcVersion;
            writeCmifResponse(tls, 0, &ver, sizeof(ver));
            return true;
        }
        case folia::BgCmdId::GetStatus: {
            if (req.meta.num_recv_buffers < 1) {
                writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
                return true;
            }
            void* dst = hipcGetBufferAddress(&req.data.recv_buffers[0]);
            const std::size_t dstSize = hipcGetBufferSize(&req.data.recv_buffers[0]);
            if (!dst || dstSize < sizeof(folia::BgStatus)) {
                writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
                return true;
            }
            folia::BgStatus st{};
            ctrl.fillStatus(st);
            std::memcpy(dst, &st, sizeof(st));
            writeCmifResponse(tls, 0);
            return true;
        }
        case folia::BgCmdId::SetQueueJson: {
            if (req.meta.num_send_buffers < 1) {
                writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
                return true;
            }
            const void* src = hipcGetBufferAddress(&req.data.send_buffers[0]);
            const std::size_t srcSize = hipcGetBufferSize(&req.data.send_buffers[0]);
            if (!src || srcSize == 0 || srcSize > 512 * 1024) {
                writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
                return true;
            }
            const std::uint32_t startIdx = readU32(0);
            const bool autoPlay = (readU32(4) != 0);
            const double startPosSec = readDouble(8);
            std::string jsonStr(static_cast<const char*>(src), srcSize);
            std::uint32_t outRev = 0;
            const bool ok = ctrl.setQueueFromJson(std::move(jsonStr), startIdx, autoPlay, startPosSec, &outRev);
            writeCmifResponse(tls, ok ? 0 : MAKERESULT(Module_Libnx, LibnxError_BadInput), &outRev, sizeof(outRev));
            return true;
        }
        case folia::BgCmdId::PlayPause:
            ctrl.playPause();
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::SetPaused:
            ctrl.setPaused(readU32(0) != 0);
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::Stop:
            ctrl.stop();
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::NextTrack:
            ctrl.nextTrack();
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::PrevTrack:
            ctrl.prevTrack();
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::PlayIndex:
            ctrl.playIndex(readU32(0));
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::SeekSeconds:
            ctrl.seekSeconds(readDouble(0));
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::SetMusicVolume:
            ctrl.setMusicVolume(readFloat(0));
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::SetGameVolume:
            ctrl.setGameVolume(readFloat(0));
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::SetLoopMode: {
            const std::uint32_t m = std::min<std::uint32_t>(readU32(0), 2u);
            ctrl.setLoopMode(static_cast<folia::BgLoopMode>(m));
            writeCmifResponse(tls, 0);
            return true;
        }
        case folia::BgCmdId::SetLyricPosition: {
            const std::uint32_t p = std::min<std::uint32_t>(readU32(0), 2u);
            ctrl.setLyricPosition(static_cast<folia::BgLyricPosition>(p));
            writeCmifResponse(tls, 0);
            return true;
        }
        case folia::BgCmdId::SetAudioQuality: {
            const std::uint32_t q = std::min<std::uint32_t>(readU32(0), 4u);
            ctrl.setAudioQuality(static_cast<folia::AudioQuality>(q));
            writeCmifResponse(tls, 0);
            return true;
        }
        case folia::BgCmdId::SetLyricOffsetMs: {
            const auto ms = static_cast<std::int32_t>(readU32(0));
            ctrl.setLyricOffsetMs(ms);
            writeCmifResponse(tls, 0);
            return true;
        }
        case folia::BgCmdId::ReloadVault:
            ctrl.reloadVaultAsync();
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::LoadLocalLibraryAndPlay:
            ctrl.loadLocalLibraryAndPlayAsync();
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::GetQueueJson: {
            if (req.meta.num_recv_buffers < 1) {
                writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
                return true;
            }
            void* dst = hipcGetBufferAddress(&req.data.recv_buffers[0]);
            const std::size_t dstSize = hipcGetBufferSize(&req.data.recv_buffers[0]);
            if (!dst || dstSize == 0) {
                writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
                return true;
            }
            const std::string qJson = ctrl.exportQueueJson();
            const std::uint32_t n = static_cast<std::uint32_t>(std::min(dstSize, qJson.size()));
            if (n > 0) std::memcpy(dst, qJson.data(), n);
            writeCmifResponse(tls, 0, &n, sizeof(n));
            return true;
        }
        case folia::BgCmdId::QuitService:
            quitRequested.store(true, std::memory_order_release);
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::GetCoverArt: {
            if (req.meta.num_recv_buffers < 1) {
                writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
                return true;
            }
            void* dst = hipcGetBufferAddress(&req.data.recv_buffers[0]);
            const std::size_t dstSize = hipcGetBufferSize(&req.data.recv_buffers[0]);
            if (!dst || dstSize < folia::kBgCoverBytes) {
                writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
                return true;
            }
            struct {
                std::uint32_t rev;
                std::uint32_t hasCover;
            } out{};
            const bool ok = ctrl.copyCoverArt(static_cast<std::uint8_t*>(dst), dstSize, out.rev);
            out.hasCover = ok ? 1u : 0u;
            writeCmifResponse(tls, 0, &out, sizeof(out));
            return true;
        }
        case folia::BgCmdId::SetCacheLimitMb:
            ctrl.setCacheLimitMb(readU32(0));
            writeCmifResponse(tls, 0);
            return true;
        case folia::BgCmdId::ClearAudioCache:
            ctrl.clearAudioCache();
            writeCmifResponse(tls, 0);
            return true;
        default:
            writeCmifResponse(tls, MAKERESULT(Module_Libnx, LibnxError_BadInput));
            return true;
    }
}

} // namespace
#endif

int main(int /*argc*/, char* /*argv*/[]) {
#if defined(__SWITCH__)
    constexpr int kMaxSessions = 4;
    Handle portHandle = INVALID_HANDLE;
    Result rc = 0;
    // Brief retry handles rapid off/on toggling in ovl-sysmodules while SM finishes port teardown
    for (int attempt = 0; attempt < 10; ++attempt) {
        rc = smRegisterService(&portHandle, smEncodeName(folia::kBgServiceName), false, kMaxSessions);
        if (R_SUCCEEDED(rc)) break;
        svcSleepThread(150000000ULL);
    }
    if (R_FAILED(rc)) {
        logMainDiag("register", "smRegisterService failed");
        return 1;
    }

    auto controller = std::make_unique<folia::sys::BgServiceController>();
    controller->init();

    Handle handles[1 + kMaxSessions]{};
    handles[0] = portHandle;
    int sessionCount = 0;
    Handle replyTarget = INVALID_HANDLE;
    std::atomic<bool> quitRequested{false};

    auto removeSession = [&](Handle target) {
        if (target == INVALID_HANDLE) return;
        for (int i = 1; i <= sessionCount; ++i) {
            if (handles[i] == target) {
                svcCloseHandle(handles[i]);
                for (int j = i; j < sessionCount; ++j) {
                    handles[j] = handles[j + 1];
                }
                handles[sessionCount] = INVALID_HANDLE;
                --sessionCount;
                return;
            }
        }
    };

    while (!quitRequested.load(std::memory_order_acquire)) {
        s32 idx = -1;
        rc = svcReplyAndReceive(&idx, handles, 1 + sessionCount, replyTarget, UINT64_MAX);
        if (R_FAILED(rc)) {
            // Check idx >= 1 FIRST so a closed peer never drops an unrelated healthy replyTarget!
            if (idx >= 1 && idx <= sessionCount) {
                removeSession(handles[idx]);
            } else if (replyTarget != INVALID_HANDLE) {
                removeSession(replyTarget);
            }
            replyTarget = INVALID_HANDLE;
            continue;
        }
        replyTarget = INVALID_HANDLE;

        if (idx == 0) {
            Handle newSess = INVALID_HANDLE;
            if (R_SUCCEEDED(svcAcceptSession(&newSess, portHandle))) {
                if (sessionCount < kMaxSessions) {
                    handles[1 + sessionCount++] = newSess;
                } else {
                    svcCloseHandle(newSess);
                }
            }
        } else if (idx >= 1 && idx <= sessionCount) {
            Handle sess = handles[idx];
            bool keepOpen = false;
            try {
                keepOpen = dispatchIpcRequest(*controller, quitRequested);
            } catch (const std::exception& e) {
                logMainDiag("dispatch", e.what());
                writeCmifResponse(armGetTls(), MAKERESULT(Module_Libnx, LibnxError_OutOfMemory));
                keepOpen = true;
            } catch (...) {
                logMainDiag("dispatch", "unknown exception");
                writeCmifResponse(armGetTls(), MAKERESULT(Module_Libnx, LibnxError_OutOfMemory));
                keepOpen = true;
            }
            if (keepOpen) {
                replyTarget = sess;
            } else {
                removeSession(sess);
            }
        }
    }

    for (int i = 1; i <= sessionCount; ++i) {
        svcCloseHandle(handles[i]);
    }
    controller->shutdown();
    controller.reset();

    svcCloseHandle(portHandle);
    smUnregisterService(smEncodeName(folia::kBgServiceName));
    return 0;
#else
    return 0;
#endif
}
