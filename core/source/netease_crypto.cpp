#include "folia/netease_crypto.hpp"
#include "folia/crypto_vault.hpp"
#include "folia/http_client.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(FOLIANX_HAS_MBEDTLS)
#include <mbedtls/bignum.h>
#endif

namespace folia {
namespace {

constexpr const char* kWeapiPresetKey = "0CoJUm6Qyw8W8jud";
constexpr const char* kWeapiIv        = "0102030405060708";
constexpr const char* kEapiKey        = "e82ckenh8dichen8";
constexpr const char* kRsaExponentHex = "010001";
constexpr const char* kRsaModulusHex  =
    "00e0b509f6259df8642dbc35662901477df22677ec152b5ff68ace615bb7b725"
    "152b3ab17a876aea8a5aa76d2e417629ec4ee341f56135fccf695280104e0312"
    "ecbda92557c93870114af6c9d05c4f7f0c3685b7a46bee255932575cce10b424"
    "d813cfe4875d3e82047b97ddef52741d546b8e289dc6935b3ece0462db0a22b8e7";

#if !defined(FOLIANX_HAS_MBEDTLS)
// Minimal 2048-bit unsigned big-integer modular exponentiation for host unit tests
struct BigUint {
    std::vector<std::uint32_t> limbs; // little-endian base 2^32

    void trim() {
        while (!limbs.empty() && limbs.back() == 0) limbs.pop_back();
    }

    static BigUint fromBytesBE(const std::vector<std::uint8_t>& bytes) {
        BigUint r;
        r.limbs.resize((bytes.size() + 3) / 4, 0);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            std::size_t rev = bytes.size() - 1 - i;
            r.limbs[rev / 4] |= static_cast<std::uint32_t>(bytes[i]) << ((rev % 4) * 8);
        }
        r.trim();
        return r;
    }

    std::vector<std::uint8_t> toBytesBE(std::size_t outLen) const {
        std::vector<std::uint8_t> out(outLen, 0);
        for (std::size_t i = 0; i < outLen; ++i) {
            std::size_t limbIdx = i / 4;
            if (limbIdx < limbs.size()) {
                out[outLen - 1 - i] = static_cast<std::uint8_t>((limbs[limbIdx] >> ((i % 4) * 8)) & 0xFFu);
            }
        }
        return out;
    }

    static int cmp(const BigUint& a, const BigUint& b) {
        if (a.limbs.size() != b.limbs.size()) return a.limbs.size() < b.limbs.size() ? -1 : 1;
        for (std::size_t i = a.limbs.size(); i-- > 0;) {
            if (a.limbs[i] != b.limbs[i]) return a.limbs[i] < b.limbs[i] ? -1 : 1;
        }
        return 0;
    }

    static BigUint sub(const BigUint& a, const BigUint& b) {
        BigUint r = a;
        std::uint64_t borrow = 0;
        for (std::size_t i = 0; i < r.limbs.size(); ++i) {
            std::uint64_t bv = (i < b.limbs.size() ? b.limbs[i] : 0u) + borrow;
            if (r.limbs[i] >= bv) {
                r.limbs[i] = static_cast<std::uint32_t>(r.limbs[i] - bv);
                borrow = 0;
            } else {
                r.limbs[i] = static_cast<std::uint32_t>((1ULL << 32) + r.limbs[i] - bv);
                borrow = 1;
            }
        }
        r.trim();
        return r;
    }

    static BigUint mul(const BigUint& a, const BigUint& b) {
        BigUint r;
        r.limbs.assign(a.limbs.size() + b.limbs.size(), 0);
        for (std::size_t i = 0; i < a.limbs.size(); ++i) {
            std::uint64_t carry = 0;
            for (std::size_t j = 0; j < b.limbs.size(); ++j) {
                std::uint64_t cur = r.limbs[i + j] + static_cast<std::uint64_t>(a.limbs[i]) * b.limbs[j] + carry;
                r.limbs[i + j] = static_cast<std::uint32_t>(cur & 0xFFFFFFFFULL);
                carry = cur >> 32;
            }
            if (carry) r.limbs[i + b.limbs.size()] += static_cast<std::uint32_t>(carry);
        }
        r.trim();
        return r;
    }

    void shl1(std::uint32_t carryIn) {
        std::uint32_t carry = carryIn;
        for (auto& limb : limbs) {
            std::uint32_t next = limb >> 31u;
            limb = (limb << 1u) | carry;
            carry = next;
        }
        if (carry) limbs.push_back(carry);
    }

    static BigUint mod(const BigUint& a, const BigUint& m) {
        if (cmp(a, m) < 0) return a;
        BigUint rem;
        for (std::size_t i = a.limbs.size(); i-- > 0;) {
            for (int bit = 31; bit >= 0; --bit) {
                rem.shl1((a.limbs[i] >> static_cast<unsigned>(bit)) & 1u);
                if (cmp(rem, m) >= 0) rem = sub(rem, m);
            }
        }
        return rem;
    }

    static BigUint modPow(BigUint base, std::uint32_t exp, const BigUint& m) {
        BigUint res;
        res.limbs.push_back(1);
        base = mod(base, m);
        while (exp > 0) {
            if (exp & 1u) res = mod(mul(res, base), m);
            exp >>= 1u;
            if (exp > 0) base = mod(mul(base, base), m);
        }
        return res;
    }
};
#endif

std::string rsaNoPaddingHex(const std::string& reversedSecret16) {
#if defined(FOLIANX_HAS_MBEDTLS)
    mbedtls_mpi X, A, E, N;
    mbedtls_mpi_init(&X);
    mbedtls_mpi_init(&A);
    mbedtls_mpi_init(&E);
    mbedtls_mpi_init(&N);

    mbedtls_mpi_read_binary(
        &A,
        reinterpret_cast<const unsigned char*>(reversedSecret16.data()),
        reversedSecret16.size());
    mbedtls_mpi_read_string(&E, 16, kRsaExponentHex);
    mbedtls_mpi_read_string(&N, 16, kRsaModulusHex);
    mbedtls_mpi_exp_mod(&X, &A, &E, &N, nullptr);

    std::array<std::uint8_t, 128> out{};
    mbedtls_mpi_write_binary(&X, out.data(), out.size());

    mbedtls_mpi_free(&X);
    mbedtls_mpi_free(&A);
    mbedtls_mpi_free(&E);
    mbedtls_mpi_free(&N);
    return hexEncode(out.data(), out.size(), false);
#else
    std::vector<std::uint8_t> baseBytes(reversedSecret16.begin(), reversedSecret16.end());
    std::vector<std::uint8_t> modBytes = hexDecode(kRsaModulusHex);
    BigUint base = BigUint::fromBytesBE(baseBytes);
    BigUint modN = BigUint::fromBytesBE(modBytes);
    BigUint res = BigUint::modPow(base, 0x010001u, modN);
    auto out = res.toBytesBE(128);
    return hexEncode(out.data(), out.size(), false);
#endif
}

} // namespace

std::string WeapiPayload::formBody() const {
    return "params=" + urlEncode(params) + "&encSecKey=" + urlEncode(encSecKey);
}

std::string EapiPayload::formBody() const {
    return "params=" + urlEncode(params);
}

WeapiPayload NeteaseCrypto::encryptWeapi(const std::string& jsonPayload, const std::string& fixedSecret16) {
    std::string secret = (fixedSecret16.size() == 16) ? fixedSecret16 : randomAlnum(16);

    // Step 1: AES-128-CBC with preset key
    auto round1 = aes128CbcEncryptPkcs7(
        reinterpret_cast<const std::uint8_t*>(jsonPayload.data()), jsonPayload.size(),
        reinterpret_cast<const std::uint8_t*>(kWeapiPresetKey),
        reinterpret_cast<const std::uint8_t*>(kWeapiIv));
    std::string b64Round1 = base64Encode(round1.data(), round1.size());

    // Step 2: AES-128-CBC with per-request secret
    auto round2 = aes128CbcEncryptPkcs7(
        reinterpret_cast<const std::uint8_t*>(b64Round1.data()), b64Round1.size(),
        reinterpret_cast<const std::uint8_t*>(secret.data()),
        reinterpret_cast<const std::uint8_t*>(kWeapiIv));

    WeapiPayload out;
    out.params = base64Encode(round2.data(), round2.size());

    // Step 3: Reverse secret and RSA-1024 raw encrypt
    std::string revSecret(secret.rbegin(), secret.rend());
    out.encSecKey = rsaNoPaddingHex(revSecret);
    return out;
}

EapiPayload NeteaseCrypto::encryptEapi(const std::string& apiPath, const std::string& jsonPayload) {
    const std::string message = "nobody" + apiPath + "use" + jsonPayload + "md5forencrypt";
    const std::string digest = md5Hex(message);
    const std::string plain = apiPath + "-36cd479b6b5-" + jsonPayload + "-36cd479b6b5-" + digest;

    auto enc = aes128EcbEncryptPkcs7(
        reinterpret_cast<const std::uint8_t*>(plain.data()), plain.size(),
        reinterpret_cast<const std::uint8_t*>(kEapiKey));

    EapiPayload out;
    out.params = hexEncode(enc.data(), enc.size(), true);
    return out;
}

std::string NeteaseCrypto::decryptEapiResponse(const std::string& responseBytes) {
    if (responseBytes.empty()) return {};
    // If already plain JSON, pass through
    if (responseBytes[0] == '{' || responseBytes[0] == '[') return responseBytes;

    std::vector<std::uint8_t> raw;
    if ((responseBytes.size() % 16u) == 0) {
        raw.assign(responseBytes.begin(), responseBytes.end());
    } else {
        raw = hexDecode(responseBytes);
    }
    if (raw.empty() || (raw.size() % 16u) != 0) return {};

    auto dec = aes128EcbDecryptPkcs7(
        raw.data(), raw.size(),
        reinterpret_cast<const std::uint8_t*>(kEapiKey));
    return std::string(dec.begin(), dec.end());
}

} // namespace folia
