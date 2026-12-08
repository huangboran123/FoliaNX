#pragma once

#include "folia/http_client.hpp"

#include <memory>

namespace folia::sys {

// Ultra-lightweight Switch-native HTTP/1.1 + HTTPS client backed directly by Horizon OS
// `bsd:s/u` (minimal ~400 KiB transfer memory) and the system `ssl` service (zero in-process
// OpenSSL/mbedTLS/libcurl RAM overhead). Lazily initializes networking on first online call.
class SwitchNativeHttpClient final : public IHttpClient {
public:
    SwitchNativeHttpClient();
    ~SwitchNativeHttpClient() override;

    SwitchNativeHttpClient(const SwitchNativeHttpClient&) = delete;
    SwitchNativeHttpClient& operator=(const SwitchNativeHttpClient&) = delete;

    // Explicit teardown called when folia-sys shuts down.
    void shutdownNetwork();

    HttpResponse send(const HttpRequest& request) override;
    HttpResponse streamGet(
        const HttpRequest& request,
        std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk) override;

    // Extended streaming GET that reports HTTP status + Content-Length / total Range size
    // immediately after response headers arrive (before body streaming starts), enabling
    // single-connection continuous audio streaming with zero per-chunk reconnects.
    // Optional `isAborted` callback is polled every <=250ms during connect/TLS/read/write
    // so track switches, seeks, and shutdown abort immediately instead of stalling.
    HttpResponse streamGetWithMeta(
        const HttpRequest& request,
        std::function<bool(int statusCode, std::int64_t contentLength, std::int64_t totalRangeSize)> onHeaders,
        std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk,
        std::function<bool()> isAborted = {}) override;

private:
    bool ensureNetworkReady();

    HttpResponse execute(
        const HttpRequest& request,
        std::function<bool(int statusCode, std::int64_t contentLength, std::int64_t totalRangeSize)> onHeaders,
        std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk,
        std::function<bool()> isAborted = {});

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::shared_ptr<SwitchNativeHttpClient> createSwitchNativeHttpClient();

} // namespace folia::sys
