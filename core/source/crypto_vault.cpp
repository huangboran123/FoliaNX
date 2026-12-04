#include "folia/crypto_vault.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <random>

#if defined(FOLIANX_HAS_MBEDTLS)
#include <mbedtls/aes.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#endif

namespace folia {
namespace {

// Portable RFC 1321 MD5 implementation (zero external dependency)
struct Md5Ctx {
    std::uint32_t state[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    std::uint64_t bitCount = 0;
    std::uint8_t buffer[64]{};

    static std::uint32_t rotl(std::uint32_t x, std::uint32_t n) {
        return (x << n) | (x >> (32u - n));
    }

    void transform(const std::uint8_t block[64]) {
        static constexpr std::uint32_t kS[64] = {
            7,12,17,22, 7,12,17,22, 7,12,17,22, 7,12,17,22,
            5, 9,14,20, 5, 9,14,20, 5, 9,14,20, 5, 9,14,20,
            4,11,16,23, 4,11,16,23, 4,11,16,23, 4,11,16,23,
            6,10,15,21, 6,10,15,21, 6,10,15,21, 6,10,15,21
        };
        static constexpr std::uint32_t kK[64] = {
            0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
            0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
            0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
            0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
            0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
            0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
            0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
            0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u
        };

        std::uint32_t m[16];
        for (int i = 0; i < 16; ++i) {
            m[i] = static_cast<std::uint32_t>(block[i * 4]) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 8u) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 16u) |
                   (static_cast<std::uint32_t>(block[i * 4 + 3]) << 24u);
        }

        std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        for (std::uint32_t i = 0; i < 64; ++i) {
            std::uint32_t f = 0, g = 0;
            if (i < 16)      { f = (b & c) | ((~b) & d); g = i; }
            else if (i < 32) { f = (d & b) | ((~d) & c); g = (5u * i + 1u) % 16u; }
            else if (i < 48) { f = b ^ c ^ d;            g = (3u * i + 5u) % 16u; }
            else             { f = c ^ (b | (~d));       g = (7u * i) % 16u; }
            std::uint32_t tmp = d;
            d = c;
            c = b;
            b = b + rotl(a + f + kK[i] + m[g], kS[i]);
            a = tmp;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    }

    void update(const std::uint8_t* data, std::size_t len) {
        std::size_t idx = static_cast<std::size_t>((bitCount / 8u) % 64u);
        bitCount += static_cast<std::uint64_t>(len) * 8u;
        std::size_t i = 0;
        if (idx > 0 && idx + len >= 64u) {
            std::memcpy(buffer + idx, data, 64u - idx);
            transform(buffer);
            i = 64u - idx;
            idx = 0;
        }
        for (; i + 64u <= len; i += 64u) {
            transform(data + i);
        }
        if (i < len) {
            std::memcpy(buffer + idx, data + i, len - i);
        }
    }

    void finish(std::uint8_t digest[16]) {
        std::uint8_t bits[8];
        for (int i = 0; i < 8; ++i) {
            bits[i] = static_cast<std::uint8_t>((bitCount >> (i * 8)) & 0xFFu);
        }
        std::size_t idx = static_cast<std::size_t>((bitCount / 8u) % 64u);
        std::size_t padLen = (idx < 56u) ? (56u - idx) : (120u - idx);
        std::uint8_t pad[120]{};
        pad[0] = 0x80u;
        update(pad, padLen);
        update(bits, 8);
        for (int i = 0; i < 4; ++i) {
            digest[i * 4 + 0] = static_cast<std::uint8_t>(state[i] & 0xFFu);
            digest[i * 4 + 1] = static_cast<std::uint8_t>((state[i] >> 8u) & 0xFFu);
            digest[i * 4 + 2] = static_cast<std::uint8_t>((state[i] >> 16u) & 0xFFu);
            digest[i * 4 + 3] = static_cast<std::uint8_t>((state[i] >> 24u) & 0xFFu);
        }
    }
};

#if !defined(FOLIANX_HAS_MBEDTLS)
// Compact FIPS-197 AES-128 fallback for host PC unit tests without mbedTLS
constexpr std::uint8_t kSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

constexpr std::uint8_t kInvSbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

std::uint8_t xtime(std::uint8_t x) { return static_cast<std::uint8_t>((x << 1u) ^ (((x >> 7u) & 1u) * 0x1bu)); }
std::uint8_t gmul(std::uint8_t a, std::uint8_t b) {
    std::uint8_t p = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1u) p ^= a;
        a = xtime(a);
        b >>= 1u;
    }
    return p;
}

void aesKeyExpand(const std::uint8_t key[16], std::uint8_t rk[176]) {
    static constexpr std::uint8_t kRcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};
    std::memcpy(rk, key, 16);
    for (int i = 4; i < 44; ++i) {
        std::uint8_t t[4];
        std::memcpy(t, rk + (i - 1) * 4, 4);
        if (i % 4 == 0) {
            std::uint8_t tmp = t[0];
            t[0] = kSbox[t[1]] ^ kRcon[i / 4 - 1];
            t[1] = kSbox[t[2]];
            t[2] = kSbox[t[3]];
            t[3] = kSbox[tmp];
        }
        for (int j = 0; j < 4; ++j) rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
    }
}

void aesEncryptBlock(const std::uint8_t in[16], std::uint8_t out[16], const std::uint8_t rk[176]) {
    std::uint8_t s[16];
    for (int i = 0; i < 16; ++i) s[i] = in[i] ^ rk[i];
    for (int r = 1; r <= 10; ++r) {
        for (int i = 0; i < 16; ++i) s[i] = kSbox[s[i]];
        // ShiftRows (column-major)
        std::uint8_t t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
        std::swap(s[2], s[10]); std::swap(s[6], s[14]);
        t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
        if (r < 10) {
            for (int c = 0; c < 4; ++c) {
                std::uint8_t* col = s + c * 4;
                std::uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                std::uint8_t x = a0 ^ a1 ^ a2 ^ a3;
                col[0] ^= x ^ xtime(a0 ^ a1);
                col[1] ^= x ^ xtime(a1 ^ a2);
                col[2] ^= x ^ xtime(a2 ^ a3);
                col[3] ^= x ^ xtime(a3 ^ a0);
            }
        }
        for (int i = 0; i < 16; ++i) s[i] ^= rk[r * 16 + i];
    }
    std::memcpy(out, s, 16);
}

void aesDecryptBlock(const std::uint8_t in[16], std::uint8_t out[16], const std::uint8_t rk[176]) {
    std::uint8_t s[16];
    for (int i = 0; i < 16; ++i) s[i] = in[i] ^ rk[160 + i];
    for (int r = 9; r >= 0; --r) {
        std::uint8_t t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        std::swap(s[2], s[10]); std::swap(s[6], s[14]);
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
        for (int i = 0; i < 16; ++i) s[i] = kInvSbox[s[i]];
        for (int i = 0; i < 16; ++i) s[i] ^= rk[r * 16 + i];
        if (r > 0) {
            for (int c = 0; c < 4; ++c) {
                std::uint8_t* col = s + c * 4;
                std::uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = gmul(a0, 0x0e) ^ gmul(a1, 0x0b) ^ gmul(a2, 0x0d) ^ gmul(a3, 0x09);
                col[1] = gmul(a0, 0x09) ^ gmul(a1, 0x0e) ^ gmul(a2, 0x0b) ^ gmul(a3, 0x0d);
                col[2] = gmul(a0, 0x0d) ^ gmul(a1, 0x09) ^ gmul(a2, 0x0e) ^ gmul(a3, 0x0b);
                col[3] = gmul(a0, 0x0b) ^ gmul(a1, 0x0d) ^ gmul(a2, 0x09) ^ gmul(a3, 0x0e);
            }
        }
    }
    std::memcpy(out, s, 16);
}
#endif

} // namespace

std::string md5Hex(const std::string& input) {
    Md5Ctx ctx;
    ctx.update(reinterpret_cast<const std::uint8_t*>(input.data()), input.size());
    std::uint8_t digest[16];
    ctx.finish(digest);
    return hexEncode(digest, 16, false);
}

std::string base64Encode(const std::uint8_t* data, std::size_t size) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    for (std::size_t i = 0; i < size; i += 3) {
        std::uint32_t v = static_cast<std::uint32_t>(data[i]) << 16u;
        if (i + 1 < size) v |= static_cast<std::uint32_t>(data[i + 1]) << 8u;
        if (i + 2 < size) v |= static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(kTab[(v >> 18u) & 0x3Fu]);
        out.push_back(kTab[(v >> 12u) & 0x3Fu]);
        out.push_back((i + 1 < size) ? kTab[(v >> 6u) & 0x3Fu] : '=');
        out.push_back((i + 2 < size) ? kTab[v & 0x3Fu] : '=');
    }
    return out;
}

std::vector<std::uint8_t> base64Decode(const std::string& encoded) {
    std::array<int, 256> lut;
    lut.fill(-1);
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 64; ++i) lut[static_cast<unsigned char>(kTab[i])] = i;

    std::vector<std::uint8_t> out;
    int val = 0, valb = -8;
    for (unsigned char c : encoded) {
        if (lut[c] == -1) continue;
        val = (val << 6) + lut[c];
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<std::uint8_t>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

std::string hexEncode(const std::uint8_t* data, std::size_t size, bool uppercase) {
    const char* digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(digits[(data[i] >> 4u) & 0x0Fu]);
        out.push_back(digits[data[i] & 0x0Fu]);
    }
    return out;
}

std::vector<std::uint8_t> hexDecode(const std::string& hex) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<std::uint8_t> out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        int hi = nibble(hex[i]);
        int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

std::string randomAlnum(std::size_t length) {
    static constexpr char kChars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<std::size_t> dist(0, sizeof(kChars) - 2);
    std::string s;
    s.reserve(length);
    for (std::size_t i = 0; i < length; ++i) s.push_back(kChars[dist(gen)]);
    return s;
}

std::vector<std::uint8_t> aes128CbcEncryptPkcs7(
    const std::uint8_t* data, std::size_t size,
    const std::uint8_t key[16], const std::uint8_t iv[16]) {
    const std::size_t pad = 16u - (size % 16u);
    std::vector<std::uint8_t> plain(size + pad);
    if (size > 0) std::memcpy(plain.data(), data, size);
    std::memset(plain.data() + size, static_cast<int>(pad), pad);

    std::vector<std::uint8_t> out(plain.size());
#if defined(FOLIANX_HAS_MBEDTLS)
    std::uint8_t ivCopy[16];
    std::memcpy(ivCopy, iv, 16);
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    mbedtls_aes_setkey_enc(&aes, key, 128);
    mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, plain.size(), ivCopy, plain.data(), out.data());
    mbedtls_aes_free(&aes);
#else
    std::uint8_t rk[176];
    aesKeyExpand(key, rk);
    std::uint8_t prev[16];
    std::memcpy(prev, iv, 16);
    for (std::size_t off = 0; off < plain.size(); off += 16) {
        std::uint8_t block[16];
        for (int i = 0; i < 16; ++i) block[i] = plain[off + i] ^ prev[i];
        aesEncryptBlock(block, out.data() + off, rk);
        std::memcpy(prev, out.data() + off, 16);
    }
#endif
    return out;
}

std::vector<std::uint8_t> aes128EcbEncryptPkcs7(
    const std::uint8_t* data, std::size_t size,
    const std::uint8_t key[16]) {
    const std::size_t pad = 16u - (size % 16u);
    std::vector<std::uint8_t> plain(size + pad);
    if (size > 0) std::memcpy(plain.data(), data, size);
    std::memset(plain.data() + size, static_cast<int>(pad), pad);

    std::vector<std::uint8_t> out(plain.size());
#if defined(FOLIANX_HAS_MBEDTLS)
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    mbedtls_aes_setkey_enc(&aes, key, 128);
    for (std::size_t off = 0; off < plain.size(); off += 16) {
        mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, plain.data() + off, out.data() + off);
    }
    mbedtls_aes_free(&aes);
#else
    std::uint8_t rk[176];
    aesKeyExpand(key, rk);
    for (std::size_t off = 0; off < plain.size(); off += 16) {
        aesEncryptBlock(plain.data() + off, out.data() + off, rk);
    }
#endif
    return out;
}

std::vector<std::uint8_t> aes128EcbDecryptPkcs7(
    const std::uint8_t* data, std::size_t size,
    const std::uint8_t key[16]) {
    if (size == 0 || (size % 16u) != 0) return {};
    std::vector<std::uint8_t> out(size);
#if defined(FOLIANX_HAS_MBEDTLS)
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    mbedtls_aes_setkey_dec(&aes, key, 128);
    for (std::size_t off = 0; off < size; off += 16) {
        mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, data + off, out.data() + off);
    }
    mbedtls_aes_free(&aes);
#else
    std::uint8_t rk[176];
    aesKeyExpand(key, rk);
    for (std::size_t off = 0; off < size; off += 16) {
        aesDecryptBlock(data + off, out.data() + off, rk);
    }
#endif
    std::uint8_t pad = out.back();
    if (pad == 0 || pad > 16 || pad > out.size()) return out;
    for (std::size_t i = 0; i < pad; ++i) {
        if (out[out.size() - 1 - i] != pad) return out;
    }
    out.resize(out.size() - pad);
    return out;
}

bool CredentialVault::saveEncryptedFile(
    const std::string& path,
    const std::string& plaintextJson,
    const std::string& passphrase) {
#if defined(FOLIANX_HAS_MBEDTLS)
    // Header: "FNXV"(4) + salt(16) + iv(12) + tag(16) + ciphertext
    std::uint8_t salt[16], iv[12], key[32], tag[16];
    std::random_device rd;
    for (auto& b : salt) b = static_cast<std::uint8_t>(rd() & 0xFFu);
    for (auto& b : iv) b = static_cast<std::uint8_t>(rd() & 0xFFu);

    mbedtls_md_context_t mdCtx;
    mbedtls_md_init(&mdCtx);
    if (mbedtls_md_setup(&mdCtx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) != 0) {
        mbedtls_md_free(&mdCtx);
        return false;
    }
    int pk = mbedtls_pkcs5_pbkdf2_hmac(
        &mdCtx,
        reinterpret_cast<const unsigned char*>(passphrase.data()), passphrase.size(),
        salt, sizeof(salt), 60000, sizeof(key), key);
    mbedtls_md_free(&mdCtx);
    if (pk != 0) return false;

    std::vector<std::uint8_t> cipher(plaintextJson.size());
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0) &&
              (mbedtls_gcm_crypt_and_tag(
                   &gcm, MBEDTLS_GCM_ENCRYPT,
                   plaintextJson.size(), iv, sizeof(iv),
                   reinterpret_cast<const unsigned char*>("FNXV"), 4,
                   reinterpret_cast<const unsigned char*>(plaintextJson.data()),
                   cipher.data(), sizeof(tag), tag) == 0);
    mbedtls_gcm_free(&gcm);
    if (!ok) return false;

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write("FNXV", 4);
    ofs.write(reinterpret_cast<const char*>(salt), sizeof(salt));
    ofs.write(reinterpret_cast<const char*>(iv), sizeof(iv));
    ofs.write(reinterpret_cast<const char*>(tag), sizeof(tag));
    ofs.write(reinterpret_cast<const char*>(cipher.data()), static_cast<std::streamsize>(cipher.size()));
    return static_cast<bool>(ofs);
#else
    (void)passphrase;
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(plaintextJson.data(), static_cast<std::streamsize>(plaintextJson.size()));
    return static_cast<bool>(ofs);
#endif
}

std::optional<std::string> CredentialVault::loadEncryptedFile(
    const std::string& path,
    const std::string& passphrase) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return std::nullopt;
    std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
#if defined(FOLIANX_HAS_MBEDTLS)
    if (raw.size() < 4 + 16 + 12 + 16 || std::memcmp(raw.data(), "FNXV", 4) != 0) {
        return std::nullopt;
    }
    const std::uint8_t* salt = raw.data() + 4;
    const std::uint8_t* iv = raw.data() + 20;
    const std::uint8_t* tag = raw.data() + 32;
    const std::uint8_t* cipher = raw.data() + 48;
    const std::size_t cipherLen = raw.size() - 48;

    std::uint8_t key[32];
    mbedtls_md_context_t mdCtx;
    mbedtls_md_init(&mdCtx);
    if (mbedtls_md_setup(&mdCtx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) != 0) {
        mbedtls_md_free(&mdCtx);
        return std::nullopt;
    }
    int pk = mbedtls_pkcs5_pbkdf2_hmac(
        &mdCtx,
        reinterpret_cast<const unsigned char*>(passphrase.data()), passphrase.size(),
        salt, 16, 60000, sizeof(key), key);
    mbedtls_md_free(&mdCtx);
    if (pk != 0) return std::nullopt;

    std::string plain(cipherLen, '\0');
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int dec = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (dec == 0) {
        dec = mbedtls_gcm_auth_decrypt(
            &gcm, cipherLen, iv, 12,
            reinterpret_cast<const unsigned char*>("FNXV"), 4,
            tag, 16, cipher,
            reinterpret_cast<unsigned char*>(plain.data()));
    }
    mbedtls_gcm_free(&gcm);
    if (dec != 0) return std::nullopt;
    return plain;
#else
    (void)passphrase;
    return std::string(raw.begin(), raw.end());
#endif
}

} // namespace folia
