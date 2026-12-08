#include "folia/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <mutex>
#include <sstream>
#include <vector>

#if defined(FOLIANX_HAS_CURL)
#include <curl/curl.h>
#endif

namespace folia {

std::string urlEncode(const std::string& value) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 2);
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string mergeCookies(const std::string& existing, const std::vector<std::string>& setCookies) {
    std::map<std::string, std::string> kv;
    auto parseList = [&](const std::string& raw, bool onlyFirstPair) {
        std::size_t pos = 0;
        while (pos < raw.size()) {
            std::size_t semi = raw.find(';', pos);
            std::string part = (semi == std::string::npos) ? raw.substr(pos) : raw.substr(pos, semi - pos);
            std::size_t first = part.find_first_not_of(" \t\r\n");
            if (first != std::string::npos) {
                part = part.substr(first);
                std::size_t eq = part.find('=');
                if (eq != std::string::npos) {
                    std::string k = part.substr(0, eq);
                    std::string v = part.substr(eq + 1);
                    while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
                    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) v.pop_back();
                    if (!k.empty()) kv[k] = v;
                }
            }
            if (onlyFirstPair || semi == std::string::npos) break;
            pos = semi + 1;
        }
    };

    parseList(existing, false);
    for (const auto& sc : setCookies) {
        parseList(sc, true);
    }

    std::string out;
    for (const auto& [k, v] : kv) {
        if (!out.empty()) out += "; ";
        out += k + "=" + v;
    }
    return out;
}

#if defined(FOLIANX_HAS_CURL)
namespace {

struct WriteContext {
    std::string* body = nullptr;
    std::function<bool(const std::uint8_t*, std::size_t)>* onChunk = nullptr;
};

std::size_t writeBodyCallback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t total = size * nmemb;
    auto* ctx = static_cast<WriteContext*>(userdata);
    if (ctx->onChunk && *ctx->onChunk) {
        if (!(*ctx->onChunk)(reinterpret_cast<const std::uint8_t*>(ptr), total)) {
            return 0;
        }
        return total;
    }
    if (ctx->body) {
        ctx->body->append(ptr, total);
    }
    return total;
}

std::size_t writeHeaderCallback(char* buffer, std::size_t size, std::size_t nitems, void* userdata) {
    const std::size_t total = size * nitems;
    auto* resp = static_cast<HttpResponse*>(userdata);
    std::string line(buffer, total);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
    }
    std::size_t colon = line.find(':');
    if (colon != std::string::npos) {
        std::string key = line.substr(0, colon);
        std::string val = line.substr(colon + 1);
        std::size_t start = val.find_first_not_of(" \t");
        val = (start == std::string::npos) ? std::string() : val.substr(start);
        std::string lowerKey = key;
        std::transform(lowerKey.begin(), lowerKey.end(), lowerKey.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (lowerKey == "set-cookie") {
            resp->setCookies.push_back(val);
        } else {
            resp->headers[lowerKey] = val;
        }
    }
    return total;
}

class CurlHttpClient final : public IHttpClient {
public:
    CurlHttpClient() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
    }

    ~CurlHttpClient() override {
        std::lock_guard<std::mutex> lock(poolMutex_);
        for (CURL* h : handlePool_) {
            if (h) curl_easy_cleanup(h);
        }
        handlePool_.clear();
    }

    HttpResponse send(const HttpRequest& request) override {
        return perform(request, nullptr);
    }

    HttpResponse streamGet(
        const HttpRequest& request,
        std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk) override {
        return perform(request, &onChunk);
    }

private:
    CURL* acquireHandle() {
        std::lock_guard<std::mutex> lock(poolMutex_);
        if (!handlePool_.empty()) {
            CURL* h = handlePool_.back();
            handlePool_.pop_back();
            curl_easy_reset(h);
            return h;
        }
        return curl_easy_init();
    }

    void releaseHandle(CURL* h, bool healthy) {
        if (!h) return;
        if (healthy) {
            std::lock_guard<std::mutex> lock(poolMutex_);
            if (handlePool_.size() < 4) {
                curl_easy_reset(h);
                handlePool_.push_back(h);
                return;
            }
        }
        curl_easy_cleanup(h);
    }

    HttpResponse perform(
        const HttpRequest& request,
        std::function<bool(const std::uint8_t*, std::size_t)>* onChunk) {
        HttpResponse resp;
        CURL* curl = acquireHandle();
        if (!curl) {
            resp.error = "curl_easy_init failed";
            return resp;
        }

        curl_slist* headerList = nullptr;
        bool hasUserAgent = false;
        bool hasRange = false;
        for (const auto& [k, v] : request.headers) {
            std::string lk = k;
            std::transform(lk.begin(), lk.end(), lk.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (lk == "user-agent") hasUserAgent = true;
            if (lk == "range") hasRange = true;
            std::string entry = k + ": " + v;
            headerList = curl_slist_append(headerList, entry.c_str());
        }
        if (!hasUserAgent) {
            headerList = curl_slist_append(
                headerList,
                "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/128.0.0.0 Safari/537.36");
        }
        if (!request.cookie.empty()) {
            std::string cookieHeader = "Cookie: " + request.cookie;
            headerList = curl_slist_append(headerList, cookieHeader.c_str());
        }

        WriteContext wctx;
        wctx.body = &resp.body;
        wctx.onChunk = onChunk;

        curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &writeBodyCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &wctx);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &writeHeaderCallback);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(request.timeoutMs));
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(std::min(request.timeoutMs, 8000)));
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, request.followRedirects ? 1L : 0L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
        // Never send Accept-Encoding: gzip on Range audio requests (can strip Content-Range on CDNs/proxies)
        if (!hasRange) {
            curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "gzip, deflate");
        }
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#if defined(__SWITCH__)
        curl_easy_setopt(curl, CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
        curl_easy_setopt(curl, CURLOPT_CAINFO, static_cast<const char*>(nullptr));
        curl_easy_setopt(curl, CURLOPT_CAPATH, static_cast<const char*>(nullptr));
#endif

        if (request.method == "POST") {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.body.size()));
        } else if (request.method != "GET") {
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
            if (!request.body.empty()) {
                curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
                curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.body.size()));
            }
        }

        CURLcode code = curl_easy_perform(curl);
        long httpCode = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
        resp.statusCode = static_cast<int>(httpCode);

        if (code != CURLE_OK) {
            resp.error = curl_easy_strerror(code);
        }

        if (headerList) curl_slist_free_all(headerList);
        releaseHandle(curl, code == CURLE_OK);
        return resp;
    }

    std::mutex poolMutex_;
    std::vector<CURL*> handlePool_;
};

} // namespace

std::shared_ptr<IHttpClient> createCurlHttpClient() {
    return std::make_shared<CurlHttpClient>();
}
#endif

} // namespace folia
