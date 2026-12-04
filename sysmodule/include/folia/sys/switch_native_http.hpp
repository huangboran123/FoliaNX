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

private:
    bool ensureNetworkReady();

    HttpResponse execute(
        const HttpRequest& request,
        std::function<bool(const std::uint8_t* data, std::size_t size)> onChunk);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::shared_ptr<SwitchNativeHttpClient> createSwitchNativeHttpClient();

} // namespace folia::sys
