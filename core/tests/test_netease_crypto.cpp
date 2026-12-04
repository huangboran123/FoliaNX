#include "folia/crypto_vault.hpp"
#include "folia/netease_crypto.hpp"

#include <cassert>
#include <iostream>

int main() {
    // Standard RFC 1321 MD5 test vector
    assert(folia::md5Hex("abc") == "900150983cd24fb0d6963f7d28e17f72");

    // Netease WEAPI encryption shape & deterministic secret check
    auto w1 = folia::NeteaseCrypto::encryptWeapi("{\"type\":1}", "0123456789abcdef");
    auto w2 = folia::NeteaseCrypto::encryptWeapi("{\"type\":1}", "0123456789abcdef");
    assert(!w1.params.empty());
    assert(w1.params == w2.params);
    assert(w1.encSecKey.size() == 256);
    assert(w1.encSecKey == w2.encSecKey);

    // Netease EAPI encrypt + decrypt round-trip
    auto eapi = folia::NeteaseCrypto::encryptEapi("/api/song/lyric/v1", "{\"id\":\"12345\"}");
    assert(!eapi.params.empty());
    auto rawBytes = folia::hexDecode(eapi.params);
    std::string rawStr(rawBytes.begin(), rawBytes.end());
    std::string dec = folia::NeteaseCrypto::decryptEapiResponse(rawStr);
    assert(dec.find("/api/song/lyric/v1-36cd479b6b5-") == 0);
    assert(dec.find("{\"id\":\"12345\"}") != std::string::npos);

    std::cout << "test_netease_crypto OK\n";
    return 0;
}
