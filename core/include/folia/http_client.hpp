#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace folia {

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
    std::string cookie;
    int timeoutMs = 12000;
    bool followRedirects = true;
};

struct HttpResponse {
    int statusCode = 0;
    std::string body;
    std::map<std::string, std::string> headers;
    std::vector<std::string> setCookies;
    std::string error;

    bool ok() const { return error.empty() && statusCode >= 200 && statusCode < 300; }
};

class IHttpClient {
public:
    virtual ~IHttpClient() = default;
    virtual HttpResponse send(const HttpRequest& request) = 0;

    // Stream download chunk callback; return false to abort.
    virtual HttpResponse streamGet(
        const HttpRequest& request,
        std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk) {
        auto resp = send(request);
        if (resp.ok() && !resp.body.empty() && onChunk) {
            onChunk(reinterpret_cast<const std::uint8_t*>(resp.body.data()), resp.body.size());
        }
        return resp;
    }

    // Stream download with immediate header inspection callback before body chunks flow.
    virtual HttpResponse streamGetWithMeta(
        const HttpRequest& request,
        std::function<bool(int statusCode, std::int64_t contentLength, std::int64_t totalRangeSize)> onHeaders,
        std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk,
        std::function<bool()> isAborted = {}) {
        bool headerChecked = false;
        auto resp = streamGet(request, [&](const std::uint8_t* data, std::size_t size) {
            if (isAborted && isAborted()) return false;
            if (!headerChecked) {
                headerChecked = true;
                if (onHeaders && !onHeaders(200, -1, -1)) return false;
            }
            return onChunk ? onChunk(data, size) : true;
        });
        return resp;
    }
};

std::string urlEncode(const std::string& value);
std::string mergeCookies(const std::string& existing, const std::vector<std::string>& setCookies);

#if defined(FOLIANX_HAS_CURL)
std::shared_ptr<IHttpClient> createCurlHttpClient();
#endif

} // namespace folia
