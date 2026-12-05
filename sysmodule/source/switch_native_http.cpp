#include "folia/sys/switch_native_http.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <vector>

#if defined(__SWITCH__)
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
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

    // Minimal sysmodule socket configuration (~400 KiB transfer memory instead of 6 MiB default)
    static const SocketInitConfig kSysSocketConfig = {
        .tcp_tx_buf_size     = 0x8000,
        .tcp_rx_buf_size     = 0x10000,
        .tcp_tx_buf_max_size = 0x10000,
        .tcp_rx_buf_max_size = 0x20000,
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
        // Prefer TLS 1.0..1.3 on HOS 11.0.0+, fall back to Auto (TLS 1.0..1.2) on older firmware
        Result rc = sslCreateContext(&impl_->sslCtx, SslVersion_Auto | SslVersion_TlsV13);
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
    std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk) {
    return execute(request, std::move(onHeaders), std::move(onChunk));
}

HttpResponse SwitchNativeHttpClient::execute(
    const HttpRequest& request,
    std::function<bool(int statusCode, std::int64_t contentLength, std::int64_t totalRangeSize)> onHeaders,
    std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk) {
    HttpResponse resp;
#if !defined(__SWITCH__)
    (void)request;
    (void)onHeaders;
    (void)onChunk;
    resp.error = "SwitchNativeHttpClient 仅支持 Switch 环境";
    return resp;
#else
    if (!ensureNetworkReady()) {
        resp.error = "网络栈初始化失败";
        return resp;
    }

    try {
    std::string currentUrl = request.url;
    std::string currentMethod = request.method.empty() ? "GET" : request.method;
    std::string currentBody = request.body;

    constexpr int kMaxRedirects = 6;
    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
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

        // 1. DNS resolve & TCP connect
        struct addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo* res = nullptr;
        if (getaddrinfo(pu.host.c_str(), pu.port.c_str(), &hints, &res) != 0 || !res) {
            resp.error = "DNS 解析失败";
            return resp;
        }

        int sock = -1;
        for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
            int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (fd < 0) continue;

            const int timeoutSec = std::max(2, (request.timeoutMs + 999) / 1000);
            struct timeval tv{};
            tv.tv_sec = timeoutSec;
            tv.tv_usec = 0;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

            if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
                sock = fd;
                break;
            }
            ::close(fd);
        }
        freeaddrinfo(res);

        if (sock < 0) {
            resp.error = "TCP 连接失败";
            return resp;
        }

        // 2. Optional Horizon OS system SSL handshake (zero in-process TLS memory!)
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
            sslConnectionSetIoMode(&sslConn, SslIoMode_Blocking);
            sslConnectionSetHostName(&sslConn, pu.host.c_str(), static_cast<u32>(pu.host.size()));

            int outFd = socketSslConnectionSetSocketDescriptor(&sslConn, ownedSock);
            if (outFd < 0 && errno != ENOENT) {
                closeTransport();
                resp.error = "SSL 绑定 Socket 失败";
                return resp;
            }

            u32 outSize = 0, totalCerts = 0;
            Result rc = sslConnectionDoHandshake(&sslConn, &outSize, &totalCerts, nullptr, 0);
            if (R_FAILED(rc)) {
                closeTransport();
                resp.error = "SSL 握手失败";
                return resp;
            }
        }

        auto writeAll = [&](const char* data, std::size_t len) -> bool {
            std::size_t sent = 0;
            while (sent < len) {
                const std::size_t chunk = std::min<std::size_t>(len - sent, 16384);
                if (useSsl) {
                    u32 wrote = 0;
                    Result rc = sslConnectionWrite(&sslConn, data + sent, static_cast<u32>(chunk), &wrote);
                    if (R_FAILED(rc) || wrote == 0) return false;
                    sent += wrote;
                } else {
                    ssize_t n = ::send(ownedSock, data + sent, chunk, 0);
                    if (n <= 0) return false;
                    sent += static_cast<std::size_t>(n);
                }
            }
            return true;
        };

        auto readSome = [&](char* buf, std::size_t maxLen) -> ssize_t {
            if (useSsl) {
                u32 got = 0;
                Result rc = sslConnectionRead(&sslConn, buf, static_cast<u32>(maxLen), &got);
                if (R_FAILED(rc)) return -1;
                return static_cast<ssize_t>(got);
            }
            return ::recv(ownedSock, buf, maxLen, 0);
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

        // 4. Read response headers
        std::string raw;
        raw.reserve(4096);
        std::vector<char> ioBufVec(16384);
        char* ioBuf = ioBufVec.data();
        const std::size_t ioBufCap = ioBufVec.size();
        std::size_t hdrEnd = std::string::npos;
        while (hdrEnd == std::string::npos && raw.size() < 65536) {
            ssize_t n = readSome(ioBuf, ioBufCap);
            if (n <= 0) break;
            raw.append(ioBuf, static_cast<std::size_t>(n));
            hdrEnd = raw.find("\r\n\r\n");
        }
        if (hdrEnd == std::string::npos) {
            closeTransport();
            resp.error = "HTTP 响应头不完整";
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
