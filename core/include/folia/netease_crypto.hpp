#pragma once

#include <string>

namespace folia {

struct WeapiPayload {
    std::string params;
    std::string encSecKey;
    std::string formBody() const;
};

struct EapiPayload {
    std::string params;
    std::string formBody() const;
};

// Pure C++ implementation of Netease Cloud Music WEAPI & EAPI crypto (zero external server)
class NeteaseCrypto {
public:
    // Encrypts JSON payload with WEAPI (double AES-128-CBC + RSA-1024)
    static WeapiPayload encryptWeapi(const std::string& jsonPayload, const std::string& fixedSecret16 = "");

    // Encrypts API path + JSON payload with EAPI (MD5 signature + AES-128-ECB)
    static EapiPayload encryptEapi(const std::string& apiPath, const std::string& jsonPayload);

    // Decrypts binary or hex EAPI response body
    static std::string decryptEapiResponse(const std::string& responseBytes);
};

} // namespace folia
