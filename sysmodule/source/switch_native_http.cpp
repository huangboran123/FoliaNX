#include "folia/sys/switch_native_http.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <vector>

#if defined(__SWITCH__)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <switch.h>
#endif

namespace folia::sys {
namespace {

struct ParsedUrl {
    bool https = false;
    std::string host;
    std::string port;
    std::string target; // path + ?query
    bool valid = false;
};

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trimAscii(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    return s;
}

ParsedUrl parseUrl(const std::string& url) {
    ParsedUrl out;
    std::size_t pos = 0;
    if (url.rfind("https://", 0) == 0) {
        out.https = true;
        pos = 8;
    } else if (url.rfind("http://", 0) == 0) {
        out.https = false;
        pos = 7;
    } else {
        return out;
    }

    const std::size_t slashPos = url.find('/', pos);
    const std::size_t queryPos = url.find('?', pos);
    std::size_t authEnd = std::min(slashPos, queryPos);
    if (authEnd == std::string::npos) authEnd = url.size();

    std::string authority = url.substr(pos, authEnd - pos);
    if (authority.empty()) return out;

    if (authority.front() == '[') {
        const std::size_t rb = authority.find(']');
        if (rb == std::string::npos) return out;
        out.host = authority.substr(1, rb - 1);
        if (rb + 1 < authority.size() && authority[rb + 1] == ':') {
            out.port = authority.substr(rb + 2);
        }
    } else {
        const std::size_t colon = authority.rfind(':');
        if (colon != std::string::npos) {
            out.host = authority.substr(0, colon);
            out.port = authority.substr(colon + 1);
        } else {
            out.host = authority;
        }
    }

    if (out.port.empty()) {
        out.port = out.https ? "443" : "80";
    }
    if (authEnd >= url.size()) {
        out.target = "/";
    } else if (url[authEnd] == '?') {
        out.target = "/" + url.substr(authEnd);
    } else {
        out.target = url.substr(authEnd);
    }

    out.valid = !out.host.empty();
    return out;
}

void logHttpDiag(const char* tag, const char* msg) {
    std::FILE* fp = std::fopen("sdmc:/switch/FoliaNX/sys_diag.log", "ab");
    if (!fp) return;
    std::fseek(fp, 0, SEEK_END);
    if (std::ftell(fp) > 32768) {
        std::fclose(fp);
        fp = std::fopen("sdmc:/switch/FoliaNX/sys_diag.log", "wb");
        if (!fp) return;
    }
    std::fprintf(fp, "[http:%s] %s\n", tag ? tag : "?", msg ? msg : "unknown");
    std::fclose(fp);
}

std::string resolveRedirectUrl(const ParsedUrl& base, const std::string& location) {
    if (location.rfind("http://", 0) == 0 || location.rfind("https://", 0) == 0) {
        return location;
    }
    const std::string scheme = base.https ? "https://" : "http://";
    const bool defaultPort = (base.https && base.port == "443") || (!base.https && base.port == "80");
    const std::string origin = scheme + base.host + (defaultPort ? std::string() : (":" + base.port));
    if (location.rfind("//", 0) == 0) {
        return (base.https ? "https:" : "http:") + location;
    }
    if (!location.empty() && location.front() == '/') {
        return origin + location;
    }
    return origin + "/" + location;
}

} // namespace

struct SwitchNativeHttpClient::Impl {
    std::mutex initMutex;
    std::mutex sslCtxMutex;
    bool networkInitialized = false;
#if defined(__SWITCH__)
    bool sslInitialized = false;
    bool sslCtxCreated = false;
    SslContext sslCtx{};
#endif
};

SwitchNativeHttpClient::SwitchNativeHttpClient()
    : impl_(std::make_unique<Impl>()) {}

SwitchNativeHttpClient::~SwitchNativeHttpClient() {
    shutdownNetwork();
}

bool SwitchNativeHttpClient::ensureNetworkReady() {
#if defined(__SWITCH__)
    std::lock_guard<std::mutex> lock(impl_->initMutex);
    if (impl_->networkInitialized) return true;

    // High-throughput sysmodule socket configuration (~946 KiB transfer memory, leaving >1.7 MiB free in 3.0 MiB heap;
    // 256..384 KiB TCP RX window saturates Switch Wi-Fi bandwidth during full-song download caching!)
    static const SocketInitConfig kSysSocketConfig = {
        .tcp_tx_buf_size     = 0x8000,
        .tcp_rx_buf_size     = 0x40000,
        .tcp_tx_buf_max_size = 0x10000,
        .tcp_rx_buf_max_size = 0x60000,
        .udp_tx_buf_size     = 0x2400,
        .udp_rx_buf_size     = 0x4000,
        .sb_efficiency       = 2,
        .num_bsd_sessions    = 4,
        .bsd_service_type    = BsdServiceType_Auto,
    };

    if (R_FAILED(socketInitialize(&kSysSocketConfig))) {
        return false;
    }
    impl_->networkInitialized = true;

    if (R_SUCCEEDED(sslInitialize(4))) {
        impl_->sslInitialized = true;
        // Prefer TLS 1.2..1.3 on HOS 11.0.0+ (do NOT combine Auto with explicit TlsV13 bitmask),
        // falling back to Auto (TLS 1.0..1.2) on older firmware.
        Result rc = sslCreateContext(&impl_->sslCtx, SslVersion_TlsV12 | SslVersion_TlsV13);
        if (R_FAILED(rc)) {
            rc = sslCreateContext(&impl_->sslCtx, SslVersion_Auto);
        }
        impl_->sslCtxCreated = R_SUCCEEDED(rc);
    }
    return true;
#else
    return false;
#endif
}

void SwitchNativeHttpClient::shutdownNetwork() {
#if defined(__SWITCH__)
    std::lock_guard<std::mutex> lock(impl_->initMutex);
    if (impl_->sslCtxCreated) {
        sslContextClose(&impl_->sslCtx);
        impl_->sslCtxCreated = false;
    }
    if (impl_->sslInitialized) {
        sslExit();
        impl_->sslInitialized = false;
    }
    if (impl_->networkInitialized) {
        socketExit();
        impl_->networkInitialized = false;
    }
#endif
}

HttpResponse SwitchNativeHttpClient::send(const HttpRequest& request) {
    return execute(request, nullptr, nullptr);
}

HttpResponse SwitchNativeHttpClient::streamGet(
    const HttpRequest& request,
    std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk) {
    return execute(request, nullptr, std::move(onChunk));
}

HttpResponse SwitchNativeHttpClient::streamGetWithMeta(
    const HttpRequest& request,
    std::function<bool(int statusCode, std::int64_t contentLength, std::int64_t totalRangeSize)> onHeaders,
    std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk,
    std::function<bool()> isAborted) {
    return execute(request, std::move(onHeaders), std::move(onChunk), std::move(isAborted));
}

HttpResponse SwitchNativeHttpClient::execute(
    const HttpRequest& request,
    std::function<bool(int statusCode, std::int64_t contentLength, std::int64_t totalRangeSize)> onHeaders,
    std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk,
    std::function<bool()> isAborted) {
    HttpResponse resp;
#if !defined(__SWITCH__)
    (void)request;
    (void)onHeaders;
    (void)onChunk;
    (void)isAborted;
    resp.error = "SwitchNativeHttpClient 仅支持 Switch 环境";
    return resp;
#else
    if (!ensureNetworkReady()) {
        resp.error = "网络栈初始化失败";
        return resp;
    }

    auto shouldAbort = [&]() -> bool {
        return isAborted && isAborted();
    };

    // Horizon OS nn::ssl (module 123) non-blocking error codes:
    // 204 = PR_WOULD_BLOCK_ERROR, 205 = PR_IO_TIMEOUT_ERROR.
    auto isSslWouldBlock = [](Result rc) -> bool {
        return R_MODULE(rc) == 123 && (R_DESCRIPTION(rc) == 204 || R_DESCRIPTION(rc) == 205);
    };

    const int ioTimeoutMs = std::clamp(request.timeoutMs > 0 ? request.timeoutMs : 12000, 3000, 30000);
    constexpr int kPollSliceMs = 250;

    try {
    std::string currentUrl = request.url;
    std::string currentMethod = request.method.empty() ? "GET" : request.method;
    std::string currentBody = request.body;

    constexpr int kMaxRedirects = 6;
    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
        if (shouldAbort()) {
            resp.error = "请求已取消";
            return resp;
        }
        resp = HttpResponse{};
        const ParsedUrl pu = parseUrl(currentUrl);
        if (!pu.valid) {
            resp.error = "无效 URL";
            return resp;
        }
        if (pu.https && !impl_->sslCtxCreated) {
            resp.error = "系统 SSL 服务不可用";
            return resp;
        }

        // 1. DNS resolve & non-blocking abortable TCP connect
        struct addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo* res = nullptr;
        if (getaddrinfo(pu.host.c_str(), pu.port.c_str(), &hints, &res) != 0 || !res) {
            resp.error = "DNS 解析失败";
            return resp;
        }

        int sock = -1;
        bool abortedDuringConnect = false;
        for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
            if (shouldAbort()) {
                abortedDuringConnect = true;
                break;
            }
            int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (fd < 0) continue;

            const int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) {
                ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            }
            int keepAlive = 1;
            ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &keepAlive, sizeof(keepAlive));
            int noDelay = 1;
            ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
            int rcvBuf = 0x60000;
            ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof(rcvBuf));

            const int cRc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
            if (cRc == 0) {
                sock = fd;
                break;
            }
            if (errno == EINPROGRESS || errno == EWOULDBLOCK) {
                const auto connStart = std::chrono::steady_clock::now();
                const int connLimitMs = std::min(ioTimeoutMs, 10000);
                bool connected = false;
                for (;;) {
                    if (shouldAbort()) {
                        abortedDuringConnect = true;
                        break;
                    }
                    const int elapsedMs = static_cast<int>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - connStart).count());
                    if (elapsedMs >= connLimitMs) break;

                    struct pollfd pfd{};
                    pfd.fd = fd;
                    pfd.events = POLLOUT;
                    const int slice = std::min(kPollSliceMs, connLimitMs - elapsedMs);
                    const int pr = ::poll(&pfd, 1, slice);
                    if (pr > 0) {
                        int soErr = 0;
                        socklen_t soLen = sizeof(soErr);
                        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen) == 0 && soErr == 0) {
                            connected = true;
                        }
                        break;
                    }
                    if (pr < 0 && errno != EINTR) break;
                }
                if (connected) {
                    sock = fd;
                    break;
                }
            }
            ::close(fd);
            if (abortedDuringConnect) break;
        }
        freeaddrinfo(res);

        if (abortedDuringConnect) {
            resp.error = "请求已取消";
            return resp;
        }
        if (sock < 0) {
            resp.error = "TCP 连接超时或失败";
            return resp;
        }

        // 2. Optional Horizon OS system SSL handshake (NonBlocking + sslConnectionPoll so it NEVER
        //    blocks for Horizon's 5-minute SslIoMode_Blocking default!)
        bool useSsl = pu.https;
        SslConnection sslConn{};
        bool sslConnOpen = false;
        int ownedSock = sock;

        auto closeTransport = [&]() {
            if (sslConnOpen) {
                sslConnectionClose(&sslConn);
                sslConnOpen = false;
            }
            if (ownedSock >= 0) {
                ::close(ownedSock);
                ownedSock = -1;
            }
        };

        if (useSsl) {
            Result createRc = 0;
            {
                // Serialize ISslContext IPC handle access across concurrent audio & cover threads
                std::lock_guard<std::mutex> sslLock(impl_->sslCtxMutex);
                createRc = sslContextCreateConnection(&impl_->sslCtx, &sslConn);
            }
            if (R_FAILED(createRc)) {
                closeTransport();
                resp.error = "SSL 连接创建失败";
                return resp;
            }
            sslConnOpen = true;

            sslConnectionSetOption(&sslConn, SslOptionType_DoNotCloseSocket, true);
            sslConnectionSetOption(&sslConn, SslOptionType_SkipDefaultVerify, true);
            sslConnectionSetVerifyOption(&sslConn, 0);
            sslConnectionSetHostName(&sslConn, pu.host.c_str(), static_cast<u32>(pu.host.size()));

            int outFd = socketSslConnectionSetSocketDescriptor(&sslConn, ownedSock);
            if (outFd < 0 && errno != ENOENT) {
                closeTransport();
                resp.error = "SSL 绑定 Socket 失败";
                return resp;
            }

            // CRITICAL (libnx ssl.h): SetIoMode MUST be called AFTER SetSocketDescriptor succeeds!
            // Calling it before SetSocketDescriptor fails silently and leaves SslIoMode_Blocking (5-min hang).
            const Result ioModeRc = sslConnectionSetIoMode(&sslConn, SslIoMode_NonBlocking);
            if (R_FAILED(ioModeRc)) {
                char diagBuf[128];
                std::snprintf(diagBuf, sizeof(diagBuf), "SetIoMode failed rc=0x%x (m=%u d=%u) host=%s",
                              ioModeRc, R_MODULE(ioModeRc), R_DESCRIPTION(ioModeRc), pu.host.c_str());
                logHttpDiag("ssl_iomode", diagBuf);
            }

            const auto hsStart = std::chrono::steady_clock::now();
            const int hsLimitMs = std::min(ioTimeoutMs, 12000);
            bool hsOk = false;
            bool hsAborted = false;
            for (;;) {
                if (shouldAbort()) {
                    hsAborted = true;
                    break;
                }
                u32 outSize = 0, totalCerts = 0;
                Result rc = sslConnectionDoHandshake(&sslConn, &outSize, &totalCerts, nullptr, 0);
                if (R_SUCCEEDED(rc)) {
                    hsOk = true;
                    break;
                }
                if (!isSslWouldBlock(rc)) {
                    char diagBuf[128];
                    std::snprintf(diagBuf, sizeof(diagBuf), "hs rc=0x%x (m=%u d=%u) host=%s",
                                  rc, R_MODULE(rc), R_DESCRIPTION(rc), pu.host.c_str());
                    logHttpDiag("ssl_hs", diagBuf);
                    break;
                }
                const int elapsedMs = static_cast<int>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - hsStart).count());
                if (elapsedMs >= hsLimitMs) break;

                u32 outEvt = 0;
                const u32 slice = static_cast<u32>(std::min(kPollSliceMs, hsLimitMs - elapsedMs));
                const auto pStart = std::chrono::steady_clock::now();
                Result prc = sslConnectionPoll(
                    &sslConn,
                    SslPollEvent_Read | SslPollEvent_Write | SslPollEvent_Except,
                    &outEvt,
                    slice);
                if (R_SUCCEEDED(prc) && (outEvt & SslPollEvent_Except)) {
                    break;
                }
                if (outEvt == 0) {
                    const auto pDur = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - pStart).count();
                    if (pDur < 10) {
                        svcSleepThread(15'000'000ULL);
                    }
                }
            }
            if (!hsOk) {
                closeTransport();
                resp.error = hsAborted ? "请求已取消" : "SSL 握手超时或失败";
                return resp;
            }
        }

        auto writeAll = [&](const char* data, std::size_t len) -> bool {
            std::size_t sent = 0;
            auto stallStart = std::chrono::steady_clock::now();
            while (sent < len) {
                if (shouldAbort()) return false;
                const std::size_t chunk = std::min<std::size_t>(len - sent, 16384);
                if (useSsl) {
                    u32 wrote = 0;
                    Result rc = sslConnectionWrite(&sslConn, data + sent, static_cast<u32>(chunk), &wrote);
                    if (R_SUCCEEDED(rc)) {
                        if (wrote == 0) return false;
                        sent += wrote;
                        stallStart = std::chrono::steady_clock::now();
                        continue;
                    }
                    if (!isSslWouldBlock(rc)) return false;
                    const int elapsedMs = static_cast<int>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - stallStart).count());
                    if (elapsedMs >= ioTimeoutMs) return false;
                    u32 outEvt = 0;
                    const u32 slice = static_cast<u32>(std::min(kPollSliceMs, ioTimeoutMs - elapsedMs));
                    const auto pStart = std::chrono::steady_clock::now();
                    Result prc = sslConnectionPoll(&sslConn, SslPollEvent_Write | SslPollEvent_Except, &outEvt, slice);
                    if (R_SUCCEEDED(prc) && (outEvt & SslPollEvent_Except)) return false;
                    if (outEvt == 0 && std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - pStart).count() < 10) {
                        svcSleepThread(15'000'000ULL);
                    }
                } else {
                    ssize_t n = ::send(ownedSock, data + sent, chunk, 0);
                    if (n > 0) {
                        sent += static_cast<std::size_t>(n);
                        stallStart = std::chrono::steady_clock::now();
                        continue;
                    }
                    if (n == 0) return false;
                    if (errno == EINTR) continue;
                    if (errno != EAGAIN && errno != EWOULDBLOCK) return false;
                    const int elapsedMs = static_cast<int>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - stallStart).count());
                    if (elapsedMs >= ioTimeoutMs) return false;
                    struct pollfd pfd{};
                    pfd.fd = ownedSock;
                    pfd.events = POLLOUT;
                    const int slice = std::min(kPollSliceMs, ioTimeoutMs - elapsedMs);
                    const int pr = ::poll(&pfd, 1, slice);
                    if (pr < 0 && errno != EINTR) return false;
                    if (pr > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) return false;
                }
            }
            return true;
        };

        // Returns: >0 bytes read, 0 clean EOF, -1 timeout or I/O error, -2 caller aborted.
        bool readTimedOutOrFailed = false;
        bool readAborted = false;
        auto readSome = [&](char* buf, std::size_t maxLen) -> ssize_t {
            const auto stallStart = std::chrono::steady_clock::now();
            for (;;) {
                if (shouldAbort()) {
                    readAborted = true;
                    return -2;
                }
                if (useSsl) {
                    u32 got = 0;
                    Result rc = sslConnectionRead(&sslConn, buf, static_cast<u32>(maxLen), &got);
                    if (R_SUCCEEDED(rc)) {
                        return static_cast<ssize_t>(got);
                    }
                    if (!isSslWouldBlock(rc)) {
                        char diagBuf[128];
                        std::snprintf(diagBuf, sizeof(diagBuf), "read rc=0x%x (m=%u d=%u) host=%s",
                                      rc, R_MODULE(rc), R_DESCRIPTION(rc), pu.host.c_str());
                        logHttpDiag("ssl_read", diagBuf);
                        readTimedOutOrFailed = true;
                        return -1;
                    }
                    const int elapsedMs = static_cast<int>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - stallStart).count());
                    if (elapsedMs >= ioTimeoutMs) {
                        readTimedOutOrFailed = true;
                        return -1;
                    }
                    u32 outEvt = 0;
                    const u32 slice = static_cast<u32>(std::min(kPollSliceMs, ioTimeoutMs - elapsedMs));
                    const auto pStart = std::chrono::steady_clock::now();
                    Result prc = sslConnectionPoll(&sslConn, SslPollEvent_Read | SslPollEvent_Except, &outEvt, slice);
                    if (R_SUCCEEDED(prc) && (outEvt & SslPollEvent_Except)) {
                        readTimedOutOrFailed = true;
                        return -1;
                    }
                    if (outEvt == 0) {
                        const auto pDur = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - pStart).count();
                        if (pDur < 2) {
                            svcSleepThread(2'000'000ULL);
                        }
                    }
                } else {
                    ssize_t n = ::recv(ownedSock, buf, maxLen, 0);
                    if (n >= 0) return n;
                    if (errno == EINTR) continue;
                    if (errno != EAGAIN && errno != EWOULDBLOCK) {
                        readTimedOutOrFailed = true;
                        return -1;
                    }
                    const int elapsedMs = static_cast<int>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - stallStart).count());
                    if (elapsedMs >= ioTimeoutMs) {
                        readTimedOutOrFailed = true;
                        return -1;
                    }
                    struct pollfd pfd{};
                    pfd.fd = ownedSock;
                    pfd.events = POLLIN;
                    const int slice = std::min(kPollSliceMs, ioTimeoutMs - elapsedMs);
                    const int pr = ::poll(&pfd, 1, slice);
                    if (pr < 0 && errno != EINTR) {
                        readTimedOutOrFailed = true;
                        return -1;
                    }
                    if (pr > 0 && (pfd.revents & (POLLERR | POLLNVAL))) {
                        readTimedOutOrFailed = true;
                        return -1;
                    }
                }
            }
        };

        // 3. Serialize HTTP/1.1 request
        std::ostringstream reqBuf;
        reqBuf << currentMethod << " " << pu.target << " HTTP/1.1\r\n";
        const bool defaultPort = (pu.https && pu.port == "443") || (!pu.https && pu.port == "80");
        reqBuf << "Host: " << pu.host << (defaultPort ? "" : (":" + pu.port)) << "\r\n";

        bool hasUa = false;
        bool hasAccept = false;
        bool hasAcceptEnc = false;
        bool hasConn = false;
        bool hasContentLen = false;
        for (const auto& kv : request.headers) {
            const std::string lk = toLowerAscii(kv.first);
            if (lk == "host") continue;
            if (lk == "user-agent") hasUa = true;
            if (lk == "accept") hasAccept = true;
            if (lk == "accept-encoding") hasAcceptEnc = true;
            if (lk == "connection") hasConn = true;
            if (lk == "content-length") hasContentLen = true;
            reqBuf << kv.first << ": " << kv.second << "\r\n";
        }
        if (!hasUa) {
            reqBuf << "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36\r\n";
        }
        if (!hasAccept) reqBuf << "Accept: */*\r\n";
        if (!hasAcceptEnc) reqBuf << "Accept-Encoding: identity\r\n";
        if (!hasConn) reqBuf << "Connection: close\r\n";
        if (!request.cookie.empty()) {
            reqBuf << "Cookie: " << request.cookie << "\r\n";
        }
        if (!currentBody.empty() && !hasContentLen) {
            reqBuf << "Content-Length: " << currentBody.size() << "\r\n";
        }
        reqBuf << "\r\n";

        const std::string hdrStr = reqBuf.str();
        if (!writeAll(hdrStr.data(), hdrStr.size()) ||
            (!currentBody.empty() && !writeAll(currentBody.data(), currentBody.size()))) {
            closeTransport();
            resp.error = "发送 HTTP 请求失败";
            return resp;
        }

        // 4. Read response headers & stream body with 64 KiB chunk buffer for full Wi-Fi throughput
        std::string raw;
        raw.reserve(4096);
        std::vector<char> ioBufVec(65536);
        char* ioBuf = ioBufVec.data();
        const std::size_t ioBufCap = ioBufVec.size();
        std::size_t hdrEnd = std::string::npos;
        while (hdrEnd == std::string::npos && raw.size() < 65536) {
            ssize_t n = readSome(ioBuf, 16384);
            if (n <= 0) break;
            raw.append(ioBuf, static_cast<std::size_t>(n));
            hdrEnd = raw.find("\r\n\r\n");
        }
        if (hdrEnd == std::string::npos) {
            closeTransport();
            resp.error = readAborted ? "请求已取消" : "HTTP 响应头超时或不完整";
            return resp;
        }

        const std::string headerBlock = raw.substr(0, hdrEnd);
        std::string leftover = raw.substr(hdrEnd + 4);
        raw.clear();
        raw.shrink_to_fit();

        // Parse status line & headers
        std::istringstream hss(headerBlock);
        std::string line;
        if (!std::getline(hss, line)) {
            closeTransport();
            resp.error = "HTTP 状态行无效";
            return resp;
        }
        if (const std::size_t sp = line.find(' '); sp != std::string::npos) {
            resp.statusCode = std::atoi(line.c_str() + sp + 1);
        }

        bool isChunked = false;
        std::int64_t contentLength = -1;
        std::int64_t totalRangeSize = -1;
        std::string location;
        while (std::getline(hss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            const std::string key = toLowerAscii(trimAscii(line.substr(0, colon)));
            const std::string val = trimAscii(line.substr(colon + 1));
            if (key == "set-cookie") {
                resp.setCookies.push_back(val);
            } else {
                resp.headers[key] = val;
            }
            if (key == "location") location = val;
            else if (key == "content-length") contentLength = std::strtoll(val.c_str(), nullptr, 10);
            else if (key == "content-range") {
                const std::size_t slash = val.rfind('/');
                if (slash != std::string::npos) {
                    const std::int64_t tot = std::strtoll(val.c_str() + slash + 1, nullptr, 10);
                    if (tot > 0) totalRangeSize = tot;
                }
            }
            else if (key == "transfer-encoding" && toLowerAscii(val).find("chunked") != std::string::npos) {
                isChunked = true;
            }
        }

        // Handle 3xx redirects before reading body
        if (request.followRedirects && !location.empty() &&
            (resp.statusCode == 301 || resp.statusCode == 302 || resp.statusCode == 303 ||
             resp.statusCode == 307 || resp.statusCode == 308)) {
            closeTransport();
            currentUrl = resolveRedirectUrl(pu, location);
            if (resp.statusCode == 303) {
                currentMethod = "GET";
                currentBody.clear();
            }
            continue;
        }

        if (onHeaders) {
            if (!onHeaders(resp.statusCode, contentLength, totalRangeSize)) {
                closeTransport();
                return resp;
            }
        }

        // 5. Read response body (supports Content-Length, Transfer-Encoding: chunked, and EOF)
        constexpr std::size_t kMaxBufferedBody = 1024 * 1024; // 1 MiB safety cap for non-streaming API calls
        bool aborted = false;
        auto emitData = [&](const char* ptr, std::size_t sz) -> bool {
            if (sz == 0) return true;
            if (onChunk) {
                if (!onChunk(reinterpret_cast<const std::uint8_t*>(ptr), sz)) {
                    aborted = true;
                    return false;
                }
                return true;
            }
            if (resp.body.size() + sz <= kMaxBufferedBody) {
                resp.body.append(ptr, sz);
                return true;
            }
            const std::size_t rem = (kMaxBufferedBody > resp.body.size()) ? (kMaxBufferedBody - resp.body.size()) : 0;
            if (rem > 0) resp.body.append(ptr, rem);
            aborted = true;
            return false;
        };

        if (currentMethod == "HEAD") {
            closeTransport();
            return resp;
        }

        bool incompleteBody = false;
        if (isChunked) {
            std::string cbuf = std::move(leftover);
            std::size_t cpos = 0;
            auto ensureBytes = [&](std::size_t need) -> bool {
                while (cbuf.size() - cpos < need) {
                    if (cpos > 4096) {
                        cbuf.erase(0, cpos);
                        cpos = 0;
                    }
                    ssize_t n = readSome(ioBuf, ioBufCap);
                    if (n <= 0) return false;
                    cbuf.append(ioBuf, static_cast<std::size_t>(n));
                }
                return true;
            };

            for (;;) {
                std::size_t crlf = std::string::npos;
                while ((crlf = cbuf.find("\r\n", cpos)) == std::string::npos) {
                    if (cbuf.size() - cpos > 128) break;
                    ssize_t n = readSome(ioBuf, ioBufCap);
                    if (n <= 0) break;
                    cbuf.append(ioBuf, static_cast<std::size_t>(n));
                }
                if (crlf == std::string::npos) break;
                const std::string sizeLine = cbuf.substr(cpos, crlf - cpos);
                cpos = crlf + 2;
                const std::size_t chunkLen = static_cast<std::size_t>(std::strtoull(sizeLine.c_str(), nullptr, 16));
                if (chunkLen == 0) break;

                std::size_t rem = chunkLen;
                while (rem > 0) {
                    if (cpos < cbuf.size()) {
                        const std::size_t avail = std::min(rem, cbuf.size() - cpos);
                        if (!emitData(cbuf.data() + cpos, avail)) break;
                        cpos += avail;
                        rem -= avail;
                    } else {
                        cbuf.clear();
                        cpos = 0;
                        ssize_t n = readSome(ioBuf, std::min(rem, ioBufCap));
                        if (n <= 0) { rem = 0; aborted = true; break; }
                        if (!emitData(ioBuf, static_cast<std::size_t>(n))) break;
                        rem -= static_cast<std::size_t>(n);
                    }
                }
                if (aborted) break;
                if (!ensureBytes(2)) break;
                cpos += 2; // trailing \r\n after chunk
            }
        } else if (contentLength >= 0) {
            std::int64_t remaining = contentLength;
            if (!leftover.empty()) {
                const std::size_t take = static_cast<std::size_t>(std::min<std::int64_t>(remaining, static_cast<std::int64_t>(leftover.size())));
                emitData(leftover.data(), take);
                remaining -= static_cast<std::int64_t>(take);
            }
            while (remaining > 0 && !aborted) {
                const std::size_t want = static_cast<std::size_t>(std::min<std::int64_t>(remaining, static_cast<std::int64_t>(ioBufCap)));
                ssize_t n = readSome(ioBuf, want);
                if (n <= 0) break;
                if (!emitData(ioBuf, static_cast<std::size_t>(n))) break;
                remaining -= static_cast<std::int64_t>(n);
            }
            if (remaining > 0 && !aborted && !readAborted) {
                incompleteBody = true;
            }
        } else {
            if (!leftover.empty()) {
                emitData(leftover.data(), leftover.size());
            }
            while (!aborted) {
                ssize_t n = readSome(ioBuf, ioBufCap);
                if (n <= 0) break;
                if (!emitData(ioBuf, static_cast<std::size_t>(n))) break;
            }
        }

        closeTransport();
        if ((readTimedOutOrFailed || incompleteBody) && !aborted && !readAborted && resp.error.empty()) {
            resp.error = readTimedOutOrFailed ? "网络读取超时或连接中断" : "连接提前关闭（数据不完整）";
        }
        return resp;
    }

    resp.error = "重定向次数过多";
    return resp;
    } catch (...) {
        resp.error = "HTTP 内部异常";
        return resp;
    }
#endif
}

std::shared_ptr<SwitchNativeHttpClient> createSwitchNativeHttpClient() {
    return std::make_shared<SwitchNativeHttpClient>();
}

} // namespace folia::sys
