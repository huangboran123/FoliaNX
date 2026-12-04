#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace folia {

// Standard utility codecs (portable across PC tests and Switch)
std::string md5Hex(const std::string& input);
std::string base64Encode(const std::uint8_t* data, std::size_t size);
std::vector<std::uint8_t> base64Decode(const std::string& encoded);
std::string hexEncode(const std::uint8_t* data, std::size_t size, bool uppercase = false);
std::vector<std::uint8_t> hexDecode(const std::string& hex);
std::string randomAlnum(std::size_t length);

// AES-128-CBC / AES-128-ECB with PKCS7 padding (uses mbedTLS on Switch, built-in FIPS-197 fallback on host)
std::vector<std::uint8_t> aes128CbcEncryptPkcs7(
    const std::uint8_t* data, std::size_t size,
    const std::uint8_t key[16], const std::uint8_t iv[16]);

std::vector<std::uint8_t> aes128EcbEncryptPkcs7(
    const std::uint8_t* data, std::size_t size,
    const std::uint8_t key[16]);

std::vector<std::uint8_t> aes128EcbDecryptPkcs7(
    const std::uint8_t* data, std::size_t size,
    const std::uint8_t key[16]);

// Local credential vault encrypted with AES-256-GCM + PBKDF2-SHA256 (Switch mbedTLS)
class CredentialVault {
public:
    static bool saveEncryptedFile(
        const std::string& path,
        const std::string& plaintextJson,
        const std::string& passphrase);

    static std::optional<std::string> loadEncryptedFile(
        const std::string& path,
        const std::string& passphrase);
};

} // namespace folia
