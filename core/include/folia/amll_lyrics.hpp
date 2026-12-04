#pragma once

#include "folia/http_client.hpp"
#include "folia/types.hpp"

#include <memory>
#include <optional>
#include <string>

namespace folia {

// Direct client for AMLL TTML DB HTTP API (https://api.amll.dev), mirroring Folia's amllApi.ts
class AmllLyricProvider {
public:
    explicit AmllLyricProvider(std::shared_ptr<IHttpClient> http);

    std::optional<LyricDocument> fetchByPlatformId(SourceId source, const std::string& songId) const;
    std::optional<LyricDocument> searchAndFetch(const std::string& title, const std::string& artist) const;

private:
    std::shared_ptr<IHttpClient> http_;
};

} // namespace folia
