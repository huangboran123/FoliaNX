#include "folia/qq_source.hpp"
#include "folia/crypto_vault.hpp"
#include "folia/json_safe.hpp"
#include "folia/lyric_parser.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <nlohmann/json.hpp>
#include <random>
#include <set>

#if defined(FOLIANX_HAS_MBEDTLS)
#include <mbedtls/aes.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/rsa.h>
#endif

namespace folia {
namespace {

using json = nlohmann::json;

constexpr const char* kQqMusicuUrl = "https://u.y.qq.com/cgi-bin/musicu.fcg";
constexpr const char* kQimeiUrl = "https://api.tencentmusic.com/tme/trpc/proxy";
constexpr const char* kQimeiAppKey = "0AND0HD6FE4HY80F";
constexpr const char* kQimeiSecret = "ZdJqM15EeO2zWc08";
constexpr const char* kQimeiSignPrefix = "qimei_qq_androidpzAuCmaFAaFaHrdakPjLIEqKrGnSOOvH";
constexpr const char* kAndroidChannelId = "10003505";
constexpr int kAndroidCt = 11;
constexpr int kAndroidVersion = 14090008;
constexpr const char* kAndroidVersionName = "14.9.0.8";
constexpr const char* kAndroidUserAgent = "QQMusic 14090008(android 10)";
constexpr const char* kWebPlayerUserAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/128.0.0.0 Safari/537.36";

constexpr const char* kQqWxAppId = "wx48db31d50e334801";
constexpr const char* kPtloginHost = "https://xui.ptlogin2.qq.com";
constexpr const char* kLoginJumpUrl = "https://graph.qq.com/oauth2.0/login_jump";
constexpr const char* kQqAuthorizeUrl = "https://graph.qq.com/oauth2.0/authorize";
constexpr const char* kQqRedirectUri = "https://y.qq.com/portal/wx_redirect.html?login_type=1&surl=https%3A%2F%2Fy.qq.com%2F";
constexpr const char* kQqWxRedirectUri = "https://y.qq.com/portal/wx_redirect.html?login_type=2&surl=https://y.qq.com/";
constexpr const char* kPreferredStreamDomain = "https://sjy6.stream.qqmusic.qq.com/";
constexpr int kQqLikedDirId = 201;

// Tencent QIMEI bootstrap RSA-1024 public modulus (from qq-music-api 3.3.9 androidDevice.js)
constexpr const char* kQimeiRsaModulusHex =
    "c4231830a2eb5fc2827170641e79d80fec51bda9a22e4b4ab37d1f205a4ae44d928cda25879f66a3429051663312a12"
    "7faf8a246bdaaf63918417e90d7c95b5908aa6a2d0f852e4a6770294a548ac1c2fe8f1f252fb826f4ac86ab9a00e7ce4"
    "7d002a56e7c4b51eb889acc60ca6adbc9f72e81f4d31b1dd7464805264530ab1d";

std::uint32_t hash33(const std::string& s, std::uint32_t seed) {
    std::uint32_t h = seed;
    for (unsigned char c : s) {
        h += (h << 5) + c;
    }
    return h & 0x7fffffffU;
}

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

long long nowMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string randomHex(std::size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<int> dist(0, 15);
    std::string out;
    out.reserve(len);
    for (std::size_t i = 0; i < len; ++i) out.push_back(kHex[dist(gen)]);
    return out;
}

std::string randomDigits(std::size_t len) {
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<int> dist(0, 9);
    std::string out;
    out.reserve(len);
    for (std::size_t i = 0; i < len; ++i) out.push_back(static_cast<char>('0' + dist(gen)));
    return out;
}

std::string randomImei() {
    std::string base = randomDigits(14);
    int sum = 0;
    for (std::size_t i = 0; i < 14; ++i) {
        int d = base[i] - '0';
        if (i % 2 == 1) {
            d *= 2;
            if (d > 9) d -= 9;
        }
        sum += d;
    }
    base.push_back(static_cast<char>('0' + ((10 - (sum % 10)) % 10)));
    return base;
}

std::string randomUuid() {
    std::string h = randomHex(32);
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-4" + h.substr(13, 3) + "-a" + h.substr(17, 3) + "-" + h.substr(20, 12);
}

std::string stripLeadingOAndZeros(std::string uin) {
    if (!uin.empty() && (uin[0] == 'o' || uin[0] == 'O')) {
        uin.erase(0, 1);
    }
    std::size_t firstNonZero = uin.find_first_not_of('0');
    if (firstNonZero == std::string::npos) return {};
    return uin.substr(firstNonZero);
}

std::string pickCanonicalMusicId(const std::string& strId, const std::string& rawId) {
    if (!strId.empty() && strId != "0") return strId;
    if (!rawId.empty() && rawId != "0") return rawId;
    return !strId.empty() ? strId : rawId;
}

std::string upgradeHttps(std::string url) {
    if (url.rfind("http://", 0) == 0) {
        url.replace(0, 7, "https://");
    }
    return url;
}

std::string extractAvatarUrl(const json& obj) {
    static constexpr const char* kKeys[] = {"logo", "headimgurl", "headpic", "avatarUrl", "head_url", "avatar", "picurl"};
    for (const char* k : kKeys) {
        std::string v = upgradeHttps(jsonStr(obj, k));
        if (!v.empty()) return v;
    }
    return {};
}

bool isPlausibleQqNumber(const std::string& id) {
    if (id.size() < 5 || id.size() > 13) return false;
    return std::all_of(id.begin(), id.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; });
}

std::string buildQqAlbumCover(const std::string& albumMid) {
    if (albumMid.empty()) return {};
    return "https://y.gtimg.cn/music/photo_new/T002R500x500M000" + albumMid + ".jpg?max_age=2592000";
}

std::string extractCookieValue(const std::string& cookieStr, const std::string& key) {
    std::size_t pos = 0;
    while (pos < cookieStr.size()) {
        std::size_t semi = cookieStr.find(';', pos);
        std::string part = (semi == std::string::npos) ? cookieStr.substr(pos) : cookieStr.substr(pos, semi - pos);
        std::size_t start = part.find_first_not_of(" \t\r\n");
        if (start != std::string::npos) {
            part = part.substr(start);
            std::size_t eq = part.find('=');
            if (eq != std::string::npos) {
                std::string k = part.substr(0, eq);
                while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
                if (k == key) {
                    std::string v = part.substr(eq + 1);
                    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) v.pop_back();
                    return v;
                }
            }
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    return {};
}

std::string extractSetCookieValue(const std::vector<std::string>& setCookies, const std::string& key, const std::string& requiredDomain = "") {
    std::string found;
    for (const auto& sc : setCookies) {
        std::size_t semi = sc.find(';');
        std::string pair = (semi == std::string::npos) ? sc : sc.substr(0, semi);
        std::string v = extractCookieValue(pair, key);
        if (v.empty()) continue;
        if (!requiredDomain.empty()) {
            std::string lowerSc = sc;
            std::transform(lowerSc.begin(), lowerSc.end(), lowerSc.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (lowerSc.find("domain=" + requiredDomain) == std::string::npos &&
                lowerSc.find("domain=." + requiredDomain) == std::string::npos) {
                continue;
            }
        }
        found = v;
    }
    return found;
}

std::vector<std::string> parsePtuiCbArgs(const std::string& body) {
    std::vector<std::string> args;
    std::size_t pos = body.find("ptuiCB(");
    if (pos == std::string::npos) return args;
    pos += 7;
    while (pos < body.size()) {
        std::size_t q1 = body.find('\'', pos);
        if (q1 == std::string::npos) break;
        std::size_t q2 = body.find('\'', q1 + 1);
        if (q2 == std::string::npos) break;
        args.push_back(body.substr(q1 + 1, q2 - q1 - 1));
        pos = q2 + 1;
    }
    return args;
}

std::string extractQueryParam(const std::string& url, const std::string& key) {
    const std::string needle = key + "=";
    std::size_t pos = url.find(needle);
    while (pos != std::string::npos) {
        bool boundaryOk = (pos == 0 || url[pos - 1] == '?' || url[pos - 1] == '&' || url[pos - 1] == '#');
        if (boundaryOk) {
            std::size_t start = pos + needle.size();
            std::size_t end = url.find_first_of("&# \r\n", start);
            return (end == std::string::npos) ? url.substr(start) : url.substr(start, end - start);
        }
        pos = url.find(needle, pos + 1);
    }
    return {};
}

bool isCredentialSafetyCode(int code) {
    return code == 1000 || code == 2000 || code == 104400 || code == 104401 || code == 100001 || code == -1000;
}

constexpr std::int64_t kQqDefaultKeyTtlSec = 3 * 24 * 3600;       // ~3 days default musickey lifetime
constexpr std::int64_t kQqRefreshLeadSec = 6 * 3600;              // Match upstream qqSessionRefresh.ts: refresh 6h before expiry
constexpr std::int64_t kQqExpiredRefreshGraceSec = 30 * 24 * 3600; // Match upstream qqAuthSessionRepository.cjs: 30-day refresh grace

#if defined(FOLIANX_HAS_MBEDTLS)
std::string formatIsoDateTime(std::int64_t epochSec) {
    std::time_t tt = static_cast<std::time_t>(epochSec);
    std::tm tmBuf{};
#if defined(_WIN32)
    gmtime_s(&tmBuf, &tt);
#else
    gmtime_r(&tt, &tmBuf);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                  tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
    return buf;
}

std::string randomBeaconId(std::int64_t epochSec) {
    std::string dt = formatIsoDateTime(epochSec);
    std::string month = dt.substr(0, 7) + "-01";
    std::string first = randomDigits(6);
    std::string second = randomDigits(9);
    static const std::set<int> kDated = {1, 2, 13, 14, 17, 18, 21, 22, 25, 26, 29, 30, 33, 34, 37, 38};
    std::string out;
    for (int k = 1; k <= 40; ++k) {
        out += "k" + std::to_string(k) + ":";
        if (kDated.count(k)) {
            out += month + first + "." + second;
        } else if (k == 3) {
            out += "0000000000000000";
        } else if (k == 4) {
            std::string h = randomHex(16);
            std::replace(h.begin(), h.end(), '0', '1');
            out += h;
        } else {
            out += randomDigits(4);
        }
        out += ";";
    }
    return out;
}

bool qimeiRsaEncrypt(const std::string& msg, std::vector<std::uint8_t>& outCipher) {
    mbedtls_rsa_context rsa;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_rsa_init(&rsa, MBEDTLS_RSA_PKCS_V15, 0);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);

    bool ok = false;
    const char* pers = "folianx_qimei";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                              reinterpret_cast<const unsigned char*>(pers), std::strlen(pers)) == 0 &&
        mbedtls_mpi_read_string(&rsa.N, 16, kQimeiRsaModulusHex) == 0 &&
        mbedtls_mpi_read_string(&rsa.E, 16, "10001") == 0) {
        rsa.len = mbedtls_mpi_size(&rsa.N);
        outCipher.assign(rsa.len, 0);
        if (mbedtls_rsa_pkcs1_encrypt(
                &rsa, mbedtls_ctr_drbg_random, &drbg, MBEDTLS_RSA_PUBLIC,
                msg.size(), reinterpret_cast<const unsigned char*>(msg.data()), outCipher.data()) == 0) {
            ok = true;
        }
    }

    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    mbedtls_rsa_free(&rsa);
    return ok;
}

bool qimeiAes128CbcEncrypt(const std::string& key16, const std::string& plain, std::vector<std::uint8_t>& outCipher) {
    if (key16.size() != 16) return false;
    const std::size_t pad = 16 - (plain.size() % 16);
    std::vector<std::uint8_t> buf(plain.begin(), plain.end());
    buf.insert(buf.end(), pad, static_cast<std::uint8_t>(pad));
    outCipher.resize(buf.size());

    unsigned char iv[16];
    std::memcpy(iv, key16.data(), 16);

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    bool ok = (mbedtls_aes_setkey_enc(&aes, reinterpret_cast<const unsigned char*>(key16.data()), 128) == 0) &&
              (mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, buf.size(), iv, buf.data(), outCipher.data()) == 0);
    mbedtls_aes_free(&aes);
    return ok;
}
#endif

// Parses QQ item_song across CgiGetDiss, uniform_get_Dissinfo, GetDetail, search & album info
Track parseQqSong(const json& item) {
    Track t;
    t.source = SourceId::QQ;
    t.id = jsonIdStr(item, "id");
    if (t.id.empty()) t.id = jsonIdStr(item, "songid");
    t.extraMid = jsonStr(item, "mid");
    if (t.extraMid.empty()) t.extraMid = jsonStr(item, "songmid");
    if (t.id.empty()) t.id = t.extraMid;

    if (const json* file = jsonObj(item, "file")) {
        t.mediaMid = jsonStr(*file, "media_mid");
        if (t.mediaMid.empty()) t.mediaMid = jsonStr(*file, "mediaMid");
    }
    if (t.mediaMid.empty()) t.mediaMid = jsonStr(item, "strMediaMid");
    if (t.mediaMid.empty()) t.mediaMid = jsonStr(item, "mediaMid");

    t.title = jsonStr(item, "title");
    if (t.title.empty()) t.title = jsonStr(item, "name");
    if (t.title.empty()) t.title = jsonStr(item, "songname");
    t.durationSec = jsonDouble(item, "interval", 0.0);

    if (const json* singers = jsonArr(item, "singer")) {
        for (const auto& s : *singers) {
            std::string nm = jsonStr(s, "name");
            if (nm.empty()) nm = jsonStr(s, "title");
            if (!nm.empty()) {
                if (!t.artist.empty()) t.artist += " / ";
                t.artist += nm;
            }
        }
    }
    if (const json* album = jsonObj(item, "album")) {
        t.album = jsonStr(*album, "name");
        if (t.album.empty()) t.album = jsonStr(*album, "title");
        std::string albumMid = jsonStr(*album, "mid");
        if (albumMid.empty()) albumMid = jsonStr(*album, "albummid");
        t.coverUrl = buildQqAlbumCover(albumMid);
    } else {
        t.album = jsonStr(item, "albumname");
        std::string albumMid = jsonStr(item, "albummid");
        if (albumMid.empty()) albumMid = jsonStr(item, "albumMid");
        t.coverUrl = buildQqAlbumCover(albumMid);
    }
    if (const json* pay = jsonObj(item, "pay")) {
        t.isVip = jsonInt(*pay, "pay_play", 0) != 0 || jsonInt(*pay, "payplay", 0) != 0;
    }
    t.playable = !t.extraMid.empty() || !t.id.empty();
    return t;
}

} // namespace

QqDirectSource::QqDirectSource(std::shared_ptr<IHttpClient> http)
    : http_(std::move(http)) {
    std::lock_guard<std::mutex> lock(mutex_);
    ensureDeviceInitializedLocked();
    account_.source = SourceId::QQ;
    account_.statusText = "未登录（可匿名搜索榜单）";
}

void QqDirectSource::ensureDeviceInitializedLocked() {
    if (!device_.openUdid.empty() && !device_.androidId.empty() && !device_.imei.empty()) return;
    device_.display = "QMAPI." + randomDigits(6) + ".001";
    device_.fingerprint = "xiaomi/iarim/sagit:10/eomam.200122.001/" + randomDigits(7) + ":user/release-keys";
    device_.procVersion = "Linux 5.4.0-54-generic-" + randomHex(8) + " (android-build@google.com)";
    device_.imei = randomImei();
    device_.androidId = randomHex(16);
    device_.openUdid = randomHex(32);
}

bool QqDirectSource::bootstrapQimei(QqAndroidDevice& device, std::int64_t signedAtSec, std::int64_t* /*outClockSkewSec*/) {
#if !defined(FOLIANX_HAS_MBEDTLS)
    (void)device;
    (void)signedAtSec;
    return false;
#else
    if (!http_) return false;
    const std::string cryptKey = randomHex(16);
    const std::string nonce = randomHex(16);
    const std::string tsStr = std::to_string(signedAtSec);
    const std::string tsMsStr = std::to_string(signedAtSec * 1000);

    json reserved = {
        {"harmony", "0"},
        {"clone", "0"},
        {"containe", ""},
        {"oz", "UhYmelwouA+V2nPWbOvLTgN2/m8jwGB+yUB5v9tysQg="},
        {"oo", "Xecjt+9S1+f8Pz2VLSxgpw=="},
        {"kelong", "0"},
        {"uptimes", formatIsoDateTime(signedAtSec - 3600)},
        {"multiUser", "0"},
        {"bod", "Xiaomi"},
        {"dv", "sagit"},
        {"firstLevel", ""},
        {"manufact", "Xiaomi"},
        {"name", "MI 6"},
        {"host", "se.infra"},
        {"kernel", device.procVersion},
    };

    json innerPayload = {
        {"androidId", device.androidId},
        {"platformId", 1},
        {"appKey", kQimeiAppKey},
        {"appVersion", kAndroidVersionName},
        {"beaconIdSrc", randomBeaconId(signedAtSec)},
        {"brand", "Xiaomi"},
        {"channelId", kAndroidChannelId},
        {"cid", ""},
        {"imei", device.imei},
        {"imsi", ""},
        {"mac", ""},
        {"model", "MI 6"},
        {"networkType", "unknown"},
        {"oaid", ""},
        {"osVersion", "Android 10,level 29"},
        {"qimei", ""},
        {"qimei36", ""},
        {"sdkVersion", "1.2.13.6"},
        {"targetSdkVersion", "33"},
        {"audit", ""},
        {"userId", "{}"},
        {"packageId", "com.tencent.qqmusic"},
        {"deviceType", "Phone"},
        {"sdkName", ""},
        {"reserved", reserved.dump()},
    };

    std::vector<std::uint8_t> encKey;
    std::vector<std::uint8_t> encParams;
    if (!qimeiRsaEncrypt(cryptKey, encKey) || !qimeiAes128CbcEncrypt(cryptKey, innerPayload.dump(), encParams)) {
        return false;
    }

    const std::string keyB64 = base64Encode(encKey.data(), encKey.size());
    const std::string paramsB64 = base64Encode(encParams.data(), encParams.size());
    const std::string extra = std::string("{\"appKey\":\"") + kQimeiAppKey + "\"}";
    const std::string bodySign = md5Hex(keyB64 + paramsB64 + tsMsStr + nonce + kQimeiSecret + extra);
    const std::string hdrSign = md5Hex(std::string(kQimeiSignPrefix) + tsStr);

    json body = {
        {"app", 0},
        {"os", 1},
        {"qimeiParams", {
            {"key", keyB64},
            {"params", paramsB64},
            {"time", tsStr},
            {"nonce", nonce},
            {"sign", bodySign},
            {"extra", extra},
        }},
    };

    HttpRequest req;
    req.method = "POST";
    req.url = kQimeiUrl;
    req.body = body.dump();
    req.timeoutMs = 8000;
    req.headers["Content-Type"] = "application/json";
    req.headers["method"] = "GetQimei";
    req.headers["service"] = "trpc.tme_datasvr.qimeiproxy.QimeiProxy";
    req.headers["appid"] = "qimei_qq_android";
    req.headers["sign"] = hdrSign;
    req.headers["User-Agent"] = "QQMusic";
    req.headers["timestamp"] = tsStr;

    auto resp = http_->send(req);
    if (!resp.ok()) return false;

    auto outer = json::parse(resp.body, nullptr, false);
    if (outer.is_discarded() || !outer.is_object()) return false;

    json inner;
    if (outer.contains("data") && outer["data"].is_string()) {
        inner = json::parse(outer["data"].get<std::string>(), nullptr, false);
    } else if (const json* d = jsonObj(outer, "data")) {
        inner = *d;
    }
    const json* qData = jsonObj(inner, "data");
    if (!qData) return false;

    std::string q16 = jsonStr(*qData, "q16");
    std::string q36 = jsonStr(*qData, "q36");
    if (q16.empty() || q36.empty()) return false;

    device.qimei = std::move(q16);
    device.qimei36 = std::move(q36);
    device.qimeiSavedAtSec = signedAtSec;
    return true;
#endif
}

bool QqDirectSource::refreshAndroidSession(QqAndroidDevice& device) {
    json comm = {
        {"ct", kAndroidCt},
        {"cv", kAndroidVersion},
        {"v", kAndroidVersion},
        {"chid", kAndroidChannelId},
        {"tmeAppID", "qqmusic"},
        {"QIMEI", device.qimei},
        {"QIMEI36", device.qimei36},
        {"OpenUDID", device.openUdid},
        {"udid", device.openUdid},
        {"OpenUDID2", device.openUdid},
        {"aid", device.androidId},
        {"os_ver", "10"},
        {"phonetype", "MI 6"},
        {"devicelevel", "29"},
        {"newdevicelevel", "29"},
        {"rom", device.fingerprint},
    };
    json payload = {
        {"comm", comm},
        {"req_0", {
            {"module", "music.getSession.session"},
            {"method", "GetSession"},
            {"param", {{"uid", device.sessionUid}, {"vkey", 0}, {"caller", 0}}},
        }},
    };

    auto resp = postRawMusicu(payload.dump(), kAndroidUserAgent, false);
    if (!resp.ok()) return false;
    auto root = json::parse(resp.body, nullptr, false);
    const json* req0 = jsonObj(root, "req_0");
    const json* data = req0 ? jsonObj(*req0, "data") : nullptr;
    const json* sess = data ? jsonObj(*data, "session") : nullptr;
    if (!sess) return false;

    std::string uid = jsonIdStr(*sess, "uid");
    std::string sid = jsonIdStr(*sess, "sid");
    if (uid.empty() || sid.empty()) return false;
    device.sessionUid = std::move(uid);
    device.sessionSid = std::move(sid);
    return true;
}

void QqDirectSource::ensureQimeiAndSession() {
    QqAndroidDevice copy;
    bool needQimei = false;
    bool needSession = false;
    const std::int64_t now = nowSeconds();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ensureDeviceInitializedLocked();
        copy = device_;
        needQimei = copy.qimei.empty() || copy.qimei36.empty() || (now - copy.qimeiSavedAtSec >= 24 * 3600);
        needSession = copy.sessionUid.empty() || copy.sessionSid.empty();
    }
    if (!needQimei && !needSession) return;

    bool changed = false;
    if (needQimei) {
        if (bootstrapQimei(copy, now)) {
            changed = true;
        }
    }
    if (needSession) {
        if (refreshAndroidSession(copy)) {
            changed = true;
        }
    }
    if (changed) {
        std::lock_guard<std::mutex> lock(mutex_);
        device_ = std::move(copy);
    }
}

std::string QqDirectSource::buildCookieHeaderLocked() const {
    if (!cred_.valid()) return {};
    std::string out = "uin=" + cred_.strMusicId +
                      "; qqmusic_uin=" + cred_.strMusicId +
                      "; qm_keyst=" + cred_.musickey +
                      "; qqmusic_key=" + cred_.musickey;
    if (cred_.loginType == 1) {
        out += "; wxuin=" + cred_.strMusicId;
    }
    return out;
}

void QqDirectSource::setOnCredentialUpdated(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    onCredentialUpdated_ = std::move(cb);
}

void QqDirectSource::notifyCredentialUpdated() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = onCredentialUpdated_;
    }
    if (cb) cb();
}

void QqDirectSource::syncAccountProfileLocked() {
    account_.source = SourceId::QQ;
    account_.authExpired = authExpired_ && cred_.valid();
    account_.loggedIn = cred_.valid() && !authExpired_;
    account_.userId = cred_.strMusicId;
    if (!cred_.nickname.empty()) {
        account_.nickname = cred_.nickname;
    } else if (cred_.valid()) {
        account_.nickname = "QQ用户 " + cred_.strMusicId;
    } else {
        account_.nickname.clear();
    }
    if (!cred_.avatarUrl.empty()) {
        account_.avatarUrl = cred_.avatarUrl;
    } else if (cred_.valid() && cred_.loginType == 2 && isPlausibleQqNumber(cred_.strMusicId)) {
        account_.avatarUrl = "https://q1.qlogo.cn/g?b=qq&nk=" + cred_.strMusicId + "&s=140";
    } else {
        account_.avatarUrl.clear();
    }
    if (account_.authExpired) {
        account_.statusText = "登录已过期 · 请重新扫码";
    } else if (account_.loggedIn) {
        account_.statusText = (cred_.loginType == 1) ? "已登录 (微信)" : "已登录 (QQ)";
        if (cred_.encryptUin.empty()) {
            account_.statusText += " · 缺少 encryptUin";
        }
    } else {
        account_.statusText = "未登录（可匿名搜索榜单）";
    }
}

HttpResponse QqDirectSource::postRawMusicu(const std::string& payloadJson, const std::string& userAgent, bool sendCookie) const {
    if (!http_) return {};
    HttpRequest req;
    req.method = "POST";
    req.url = kQqMusicuUrl;
    req.body = payloadJson;
    if (sendCookie) {
        std::lock_guard<std::mutex> lock(mutex_);
        req.cookie = buildCookieHeaderLocked();
    }
    req.headers["Content-Type"] = "application/json; charset=UTF-8";
    req.headers["User-Agent"] = userAgent;
    req.headers["Referer"] = "https://y.qq.com/";
    req.headers["Origin"] = "https://y.qq.com";
    return http_->send(req);
}

QqDirectSource::MusicuCallResult QqDirectSource::callAndroidMusicu(
    const std::string& module,
    const std::string& method,
    const std::string& paramJson,
    bool withCredential,
    int overrideLoginType,
    int overrideCt,
    int overrideCv) {
    MusicuCallResult out;
    if (!http_) return out;

    ensureQimeiAndSession();

    QqAndroidDevice dev;
    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        dev = device_;
        cred = cred_;
    }

    json comm = {
        {"ct", overrideCt > 0 ? overrideCt : kAndroidCt},
        {"cv", overrideCv > 0 ? overrideCv : kAndroidVersion},
        {"v", overrideCv > 0 ? overrideCv : kAndroidVersion},
        {"chid", kAndroidChannelId},
        {"tmeAppID", "qqmusic"},
        {"QIMEI", dev.qimei},
        {"QIMEI36", dev.qimei36},
        {"OpenUDID", dev.openUdid},
        {"udid", dev.openUdid},
        {"OpenUDID2", dev.openUdid},
        {"aid", dev.androidId},
        {"os_ver", "10"},
        {"phonetype", "MI 6"},
        {"devicelevel", "29"},
        {"newdevicelevel", "29"},
        {"rom", dev.fingerprint},
    };
    if (!dev.sessionUid.empty()) comm["uid"] = dev.sessionUid;
    if (!dev.sessionSid.empty()) comm["sid"] = dev.sessionSid;

    if (withCredential && cred.valid()) {
        comm["qq"] = cred.strMusicId;
        comm["authst"] = cred.musickey;
        comm["tmeLoginType"] = (overrideLoginType > 0) ? overrideLoginType : cred.loginType;
    } else if (overrideLoginType > 0) {
        comm["tmeLoginType"] = overrideLoginType;
    }

    auto paramObj = json::parse(paramJson, nullptr, false);
    if (paramObj.is_discarded()) paramObj = json::object();

    json payload = {
        {"comm", comm},
        {"req_0", {
            {"module", module},
            {"method", method},
            {"param", paramObj},
        }},
    };

    auto resp = postRawMusicu(payload.dump(), kAndroidUserAgent, withCredential && cred.valid());
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return out;

    out.globalCode = jsonInt(root, "code", -1);
    const json* req0 = jsonObj(root, "req_0");
    if (!req0) return out;
    out.upstreamCode = jsonInt(*req0, "code", -1);
    if (out.globalCode == 0 && out.upstreamCode == 0) {
        if (const json* data = jsonObj(*req0, "data")) {
            out.ok = true;
            out.dataJson = data->dump();
        }
    }
    return out;
}

QqDirectSource::MusicuCallResult QqDirectSource::callWebPlayerMusicu(
    const std::string& module,
    const std::string& method,
    const std::string& paramJson) {
    MusicuCallResult out;
    if (!http_) return out;

    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
    }
    if (!cred.valid()) return out;

    const std::uint32_t gtk = hash33(cred.musickey, 5381);
    auto paramObj = json::parse(paramJson, nullptr, false);
    if (paramObj.is_discarded()) paramObj = json::object();

    json payload = {
        {"comm", {
            {"ct", 24},
            {"cv", 4747474},
            {"platform", "yqq.json"},
            {"format", "json"},
            {"inCharset", "utf-8"},
            {"outCharset", "utf-8"},
            {"notice", 0},
            {"needNewCode", 1},
            {"uin", cred.strMusicId},
            {"g_tk", gtk},
            {"g_tk_new_20200303", gtk},
        }},
        {"req_0", {
            {"module", module},
            {"method", method},
            {"param", paramObj},
        }},
    };

    auto resp = postRawMusicu(payload.dump(), kWebPlayerUserAgent, true);
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return out;
    out.globalCode = jsonInt(root, "code", -1);
    const json* req0 = jsonObj(root, "req_0");
    if (!req0) return out;
    out.upstreamCode = jsonInt(*req0, "code", -1);
    if (out.globalCode == 0 && out.upstreamCode == 0) {
        if (const json* data = jsonObj(*req0, "data")) {
            out.ok = true;
            out.dataJson = data->dump();
        }
    }
    return out;
}

std::vector<Playlist> QqDirectSource::explorePlaylists() {
    struct TopDef { const char* id; const char* name; const char* desc; const char* cover; };
    static constexpr TopDef kTops[] = {
        {"26", "QQ 热歌榜", "QQ 音乐全站热门单曲排行", "https://y.gtimg.cn/music/photo_new/T003R300x300M0000018aS110c4pP0.jpg"},
        {"27", "QQ 新歌榜", "每日最新发行热门单曲", "https://y.gtimg.cn/music/photo_new/T003R300x300M000002d062G2sF7zC.jpg"},
        {"62", "QQ 飙升榜", "全站热度飙升最快单曲", "https://y.gtimg.cn/music/photo_new/T003R300x300M000003K81xB177N0J.jpg"},
        {"4",  "QQ 流行指数榜", "实时流行热度风向标", "https://y.gtimg.cn/music/photo_new/T003R300x300M000001Y3J8e110s8R.jpg"},
    };
    std::vector<Playlist> out;

    // 1. Live toplists from official QQ toplist module (with real cover art!)
    bool gotLiveCharts = false;
    {
        json payload = {
            {"comm", {{"ct", 24}, {"cv", 0}}},
            {"req_0", {
                {"module", "musicToplist.ToplistInfoServer"},
                {"method", "GetAll"},
                {"param", json::object()},
            }},
        };
        auto resp = postRawMusicu(payload.dump(), kWebPlayerUserAgent, false);
        if (resp.ok()) {
            auto root = json::parse(resp.body, nullptr, false);
            const json* req0 = jsonObj(root, "req_0");
            const json* data = req0 ? jsonObj(*req0, "data") : nullptr;
            const json* groups = data ? jsonArr(*data, "group") : nullptr;
            if (groups) {
                for (const auto& grp : *groups) {
                    const json* list = jsonArr(grp, "toplist");
                    if (!list) continue;
                    for (const auto& tp : *list) {
                        std::string id = jsonIdStr(tp, "topId");
                        std::string title = jsonStr(tp, "title");
                        if (id.empty() || title.empty()) continue;
                        Playlist pl;
                        pl.source = SourceId::QQ;
                        pl.kind = CollectionKind::Chart;
                        pl.id = "toplist:" + id;
                        pl.name = title;
                        pl.description = jsonStr(tp, "intro");
                        if (pl.description.empty()) pl.description = jsonStr(tp, "updateTips");
                        pl.coverUrl = upgradeHttps(jsonStr(tp, "headPicUrl"));
                        if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(tp, "frontPicUrl"));
                        pl.creator = "QQ 音乐官方榜单";
                        pl.trackCount = jsonUInt(tp, "totalNum", 0u);
                        out.push_back(std::move(pl));
                        gotLiveCharts = true;
                        if (out.size() >= 10) break;
                    }
                    if (out.size() >= 10) break;
                }
            }
        }
    }

    if (!gotLiveCharts) {
        for (const auto& d : kTops) {
            Playlist pl;
            pl.source = SourceId::QQ;
            pl.kind = CollectionKind::Chart;
            pl.id = std::string("toplist:") + d.id;
            pl.name = d.name;
            pl.description = d.desc;
            pl.coverUrl = d.cover;
            pl.creator = "QQ 音乐官方榜单";
            out.push_back(std::move(pl));
        }
    }

    // 2. Official recommended playlists square
    {
        json payload = {
            {"comm", {{"ct", 24}, {"cv", 0}}},
            {"req_0", {
                {"module", "music.playlist.PlaylistSquare"},
                {"method", "GetRecommendFeed"},
                {"param", {{"From", 0}, {"Size", 12}}},
            }},
        };
        auto resp = postRawMusicu(payload.dump(), kWebPlayerUserAgent, false);
        if (resp.ok()) {
            auto root = json::parse(resp.body, nullptr, false);
            const json* req0 = jsonObj(root, "req_0");
            const json* data = req0 ? jsonObj(*req0, "data") : nullptr;
            const json* vlist = data ? jsonArr(*data, "v_list") : nullptr;
            if (!vlist && data) vlist = jsonArr(*data, "list");
            if (vlist) {
                for (const auto& item : *vlist) {
                    std::string tid = jsonIdStr(item, "tid");
                    if (tid.empty()) tid = jsonIdStr(item, "content_id");
                    std::string title = jsonStr(item, "title");
                    if (tid.empty() || title.empty()) continue;
                    Playlist pl;
                    pl.source = SourceId::QQ;
                    pl.kind = CollectionKind::Playlist;
                    pl.id = tid;
                    pl.name = title;
                    pl.description = jsonStr(item, "rcmdcontent");
                    pl.coverUrl = upgradeHttps(jsonStr(item, "cover_url_big"));
                    if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(item, "cover"));
                    pl.creator = jsonStr(item, "username", "QQ 音乐推荐");
                    out.push_back(std::move(pl));
                }
            }
        }
    }

    return out;
}

std::vector<Playlist> QqDirectSource::getUserPlaylists() {
    std::vector<Playlist> out;
    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
    }
    if (!http_ || !cred.valid()) return out;

    std::vector<Playlist> likedFirst;
    std::vector<Playlist> ownedList;
    std::vector<Playlist> collectedList;
    std::set<std::string> seenIds;

    // 1. Created playlists & "我喜欢" (dirId == 201) via GetPlaylistByUin (exact qq-music-api 3.3.9 call!)
    {
        json param = {{"uin", cred.strMusicId}};
        auto res = callAndroidMusicu("music.musicasset.PlaylistBaseRead", "GetPlaylistByUin", param.dump(), true);
        if (res.ok) {
            auto data = json::parse(res.dataJson, nullptr, false);
            if (const json* vPlaylist = jsonArr(data, "v_playlist")) {
                for (const auto& item : *vPlaylist) {
                    int dirId = jsonInt(item, "dirId", 0);
                    if (dirId == 0) dirId = jsonInt(item, "dirid", 0);
                    std::string tid = jsonIdStr(item, "tid");
                    std::string name = jsonStr(item, "dirName");
                    if (name.empty()) name = jsonStr(item, "dirname");
                    if (name.empty()) name = jsonStr(item, "title");
                    if (dirId == kQqLikedDirId && name.empty()) name = "我喜欢";
                    if (name.empty()) continue;

                    std::string dedupKey = (!tid.empty() && tid != "0") ? tid : ("dir:" + std::to_string(dirId));
                    if (!seenIds.insert(dedupKey).second) continue;

                    Playlist pl;
                    pl.source = SourceId::QQ;
                    pl.id = (!tid.empty() && tid != "0") ? tid : ("dir:" + std::to_string(dirId));
                    pl.name = name;
                    pl.description = jsonStr(item, "desc");
                    pl.coverUrl = upgradeHttps(jsonStr(item, "bigpicUrl"));
                    if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(item, "picUrl"));
                    if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(item, "picurl"));
                    if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(item, "logo"));
                    pl.trackCount = jsonUInt(item, "songNum", 0u);
                    if (pl.trackCount == 0) pl.trackCount = jsonUInt(item, "songnum", 0u);
                    pl.creator = cred.nickname.empty() ? "我的 QQ 音乐" : cred.nickname;
                    pl.dirId = dirId;
                    pl.isOwned = true;
                    pl.isLiked = (dirId == kQqLikedDirId);
                    pl.kind = pl.isLiked ? CollectionKind::Liked : CollectionKind::OwnedPlaylist;

                    if (pl.isLiked) likedFirst.push_back(std::move(pl));
                    else ownedList.push_back(std::move(pl));
                }
            }
        }
    }

    // Ensure "我喜欢" card always exists when encryptUin is available (even if GetPlaylistByUin omits empty liked dir)
    if (likedFirst.empty() && !cred.encryptUin.empty()) {
        Playlist liked;
        liked.source = SourceId::QQ;
        liked.kind = CollectionKind::Liked;
        liked.id = "liked:201";
        liked.name = "我喜欢";
        liked.description = "QQ 音乐红心喜欢的歌曲";
        liked.creator = cred.nickname.empty() ? "我的 QQ 音乐" : cred.nickname;
        liked.dirId = kQqLikedDirId;
        liked.isOwned = true;
        liked.isLiked = true;
        likedFirst.push_back(std::move(liked));
    }

    // 2. Collected / Subscribed playlists via PlaylistFavRead / CgiGetPlaylistFavInfo (requires encryptUin!)
    if (!cred.encryptUin.empty()) {
        json param = {
            {"uin", cred.encryptUin},
            {"offset", 0},
            {"size", 100},
        };
        auto res = callAndroidMusicu("music.musicasset.PlaylistFavRead", "CgiGetPlaylistFavInfo", param.dump(), true);
        if (res.ok) {
            auto data = json::parse(res.dataJson, nullptr, false);
            if (const json* vList = jsonArr(data, "v_list")) {
                for (const auto& item : *vList) {
                    std::string tid = jsonIdStr(item, "tid");
                    if (tid.empty()) tid = jsonIdStr(item, "dissid");
                    if (tid.empty() || tid == "0") continue;
                    if (!seenIds.insert(tid).second) continue;

                    std::string name = jsonStr(item, "name");
                    if (name.empty()) name = jsonStr(item, "dirName");
                    if (name.empty()) name = jsonStr(item, "dirname");
                    if (name.empty()) name = jsonStr(item, "dissname");
                    if (name.empty()) name = jsonStr(item, "title");
                    if (name.empty()) continue;

                    Playlist pl;
                    pl.source = SourceId::QQ;
                    pl.kind = CollectionKind::CollectedPlaylist;
                    pl.id = tid;
                    pl.name = name;
                    pl.description = jsonStr(item, "desc");
                    pl.coverUrl = upgradeHttps(jsonStr(item, "bigpicUrl"));
                    if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(item, "picUrl"));
                    if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(item, "logo"));
                    if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(item, "albumPicUrl"));
                    pl.trackCount = jsonUInt(item, "songnum", 0u);
                    if (pl.trackCount == 0) pl.trackCount = jsonUInt(item, "songNum", 0u);
                    if (const json* creator = jsonObj(item, "creator")) {
                        pl.creator = jsonStr(*creator, "nick");
                        if (pl.creator.empty()) pl.creator = jsonStr(*creator, "nickname");
                    }
                    if (pl.creator.empty()) pl.creator = jsonStr(item, "nickname", "收藏歌单");
                    pl.isOwned = false;
                    pl.isLiked = false;
                    collectedList.push_back(std::move(pl));
                }
            }
        }
    }

    // 3. Legacy fallback if user pasted manual cookie without encryptUin
    if (collectedList.empty() && cred.encryptUin.empty()) {
        HttpRequest req;
        req.url = "https://c.y.qq.com/fav/fcgi-bin/fcg_get_profile_order_asset.fcg"
                  "?ct=20&cid=205360956&userid=" + urlEncode(cred.strMusicId) +
                  "&reqtype=3&sin=0&ein=49&format=json";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            req.cookie = buildCookieHeaderLocked();
        }
        req.headers["Referer"] = "https://y.qq.com/";
        auto resp = http_->send(req);
        if (resp.ok()) {
            auto root = json::parse(resp.body, nullptr, false);
            const json* data = jsonObj(root, "data");
            const json* cdlist = data ? jsonArr(*data, "cdlist") : nullptr;
            if (cdlist) {
                for (const auto& item : *cdlist) {
                    std::string tid = jsonIdStr(item, "dissid");
                    if (tid.empty() || !seenIds.insert(tid).second) continue;
                    Playlist pl;
                    pl.source = SourceId::QQ;
                    pl.kind = CollectionKind::CollectedPlaylist;
                    pl.id = tid;
                    pl.name = jsonStr(item, "dissname");
                    pl.coverUrl = upgradeHttps(jsonStr(item, "logo"));
                    pl.trackCount = jsonUInt(item, "songnum", 0u);
                    pl.creator = jsonStr(item, "nickname", "收藏歌单");
                    collectedList.push_back(std::move(pl));
                }
            }
        }
    }

    out.insert(out.end(), std::make_move_iterator(likedFirst.begin()), std::make_move_iterator(likedFirst.end()));
    out.insert(out.end(), std::make_move_iterator(ownedList.begin()), std::make_move_iterator(ownedList.end()));
    out.insert(out.end(), std::make_move_iterator(collectedList.begin()), std::make_move_iterator(collectedList.end()));
    return out;
}

std::vector<Playlist> QqDirectSource::getUserAlbums() {
    std::vector<Playlist> out;
    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
    }
    if (!http_ || !cred.valid()) return out;

    // Exact endpoint verified in qq-music-api 3.3.9 authenticatedReads.js (FAVORITE_ASSET_URL, reqtype=2)
    HttpRequest req;
    req.url = "https://c.y.qq.com/fav/fcgi-bin/fcg_get_profile_order_asset.fcg"
              "?ct=20&cid=205360956&userid=" + urlEncode(cred.strMusicId) +
              "&reqtype=2&sin=0&ein=49&format=json";
    {
        std::lock_guard<std::mutex> lock(mutex_);
        req.cookie = buildCookieHeaderLocked();
    }
    req.headers["Referer"] = "https://y.qq.com/";
    req.headers["User-Agent"] = kWebPlayerUserAgent;
    auto resp = http_->send(req);
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    const json* data = jsonObj(root, "data");
    const json* list = data ? jsonArr(*data, "albumlist") : nullptr;
    if (!list) return out;

    for (const auto& item : *list) {
        std::string mid = jsonStr(item, "albummid");
        if (mid.empty()) mid = jsonStr(item, "albumMID");
        std::string name = jsonStr(item, "albumname");
        if (name.empty()) name = jsonStr(item, "albumName");
        if (mid.empty() || name.empty()) continue;

        Playlist al;
        al.source = SourceId::QQ;
        al.kind = CollectionKind::Album;
        al.id = mid;
        al.name = name;
        al.coverUrl = upgradeHttps(jsonStr(item, "pic"));
        if (al.coverUrl.empty()) al.coverUrl = buildQqAlbumCover(mid);
        al.trackCount = jsonUInt(item, "songnum", 0u);
        al.creator = jsonStr(item, "singername");
        if (al.creator.empty()) {
            if (const json* singers = jsonArr(item, "singer"); singers && !singers->empty()) {
                al.creator = jsonStr((*singers)[0], "name");
            }
        }
        out.push_back(std::move(al));
    }
    return out;
}

std::optional<Playlist> QqDirectSource::getAlbumDetail(const std::string& albumMid) {
    if (!http_ || albumMid.empty()) return std::nullopt;

    // 1. musicu AlbumSongList (modern endpoint)
    {
        json param = {
            {"albumMid", albumMid},
            {"begin", 0},
            {"num", 100},
            {"order", 2},
        };
        auto res = callAndroidMusicu("music.musichallAlbum.AlbumSongList", "GetAlbumSongList", param.dump(), true);
        if (res.ok) {
            auto data = json::parse(res.dataJson, nullptr, false);
            if (const json* songList = jsonArr(data, "songList")) {
                Playlist al;
                al.source = SourceId::QQ;
                al.kind = CollectionKind::Album;
                al.id = albumMid;
                al.coverUrl = buildQqAlbumCover(albumMid);
                for (const auto& entry : *songList) {
                    const json* info = jsonObj(entry, "songInfo");
                    Track t = parseQqSong(info ? *info : entry);
                    if (t.coverUrl.empty()) t.coverUrl = al.coverUrl;
                    if (al.name.empty() && !t.album.empty()) al.name = t.album;
                    if (al.creator.empty() && !t.artist.empty()) al.creator = t.artist;
                    if (!t.title.empty()) al.tracks.push_back(std::move(t));
                }
                al.trackCount = al.tracks.size();
                if (!al.tracks.empty()) return al;
            }
        }
    }

    // 2. Fallback: legacy fcg_v8_album_info_cp.fcg
    HttpRequest req;
    req.url = "https://c.y.qq.com/v8/fcg-bin/fcg_v8_album_info_cp.fcg?albummid=" + urlEncode(albumMid) + "&format=json";
    req.headers["Referer"] = "https://y.qq.com/";
    auto resp = http_->send(req);
    if (!resp.ok()) return std::nullopt;

    auto root = json::parse(resp.body, nullptr, false);
    const json* data = jsonObj(root, "data");
    if (!data) return std::nullopt;

    Playlist al;
    al.source = SourceId::QQ;
    al.kind = CollectionKind::Album;
    al.id = albumMid;
    al.name = jsonStr(*data, "name");
    al.description = jsonStr(*data, "desc");
    al.creator = jsonStr(*data, "singername");
    al.coverUrl = buildQqAlbumCover(albumMid);
    if (const json* list = jsonArr(*data, "list")) {
        for (const auto& item : *list) {
            Track t = parseQqSong(item);
            if (t.album.empty()) t.album = al.name;
            if (t.coverUrl.empty()) t.coverUrl = al.coverUrl;
            if (!t.title.empty()) al.tracks.push_back(std::move(t));
        }
    }
    al.trackCount = al.tracks.size();
    return al;
}

std::vector<Track> QqDirectSource::getDailyRecommend() {
    std::vector<Track> out;
    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
    }
    if (!http_ || !cred.valid()) return out;

    // Exact qq-music-api 3.3.9 recommend/dailySongs.js: dirid=202, optype=3
    json param = {
        {"dirid", 202},
        {"optype", 3},
        {"tag", 1},
        {"userinfo", 0},
        {"pic_dpi", 300},
    };
    auto res = callAndroidMusicu("music.srfDissInfo.aiDissInfo", "uniform_get_Dissinfo", param.dump(), true);
    if (!res.ok) return out;

    auto data = json::parse(res.dataJson, nullptr, false);
    if (const json* songs = jsonArr(data, "songlist")) {
        out.reserve(songs->size());
        for (const auto& item : *songs) {
            out.push_back(parseQqSong(item));
        }
    }
    return out;
}

std::optional<Playlist> QqDirectSource::readOwnedOrLikedDiss(long long disstid, int dirId, const std::string& fallbackName) {
    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
    }
    if (cred.encryptUin.empty()) return std::nullopt;

    Playlist pl;
    pl.source = SourceId::QQ;
    pl.kind = (dirId == kQqLikedDirId) ? CollectionKind::Liked : CollectionKind::OwnedPlaylist;
    pl.dirId = dirId;
    pl.isOwned = true;
    pl.isLiked = (dirId == kQqLikedDirId);
    pl.id = disstid > 0 ? std::to_string(disstid) : ("liked:" + std::to_string(dirId));
    pl.name = fallbackName;

    // Exact qq-music-api 3.3.9 authenticatedReads.js: music.srfDissInfo.DissInfo / CgiGetDiss
    for (int page = 0; page < 3; ++page) {
        const int offset = page * 100;
        json param = {
            {"disstid", (dirId == kQqLikedDirId) ? 0LL : disstid},
            {"dirid", dirId},
            {"tag", true},
            {"song_begin", offset},
            {"song_num", 100},
            {"userinfo", true},
            {"orderlist", true},
            {"enc_host_uin", cred.encryptUin},
        };
        auto res = callAndroidMusicu("music.srfDissInfo.DissInfo", "CgiGetDiss", param.dump(), true);
        if (!res.ok) {
            if (page == 0) return std::nullopt;
            break;
        }
        auto data = json::parse(res.dataJson, nullptr, false);
        if (page == 0) {
            if (const json* dirinfo = jsonObj(data, "dirinfo")) {
                std::string title = jsonStr(*dirinfo, "title");
                if (!title.empty()) pl.name = title;
                pl.description = jsonStr(*dirinfo, "desc");
                std::string pic = upgradeHttps(jsonStr(*dirinfo, "picurl"));
                if (!pic.empty()) pl.coverUrl = pic;
                if (const json* creator = jsonObj(*dirinfo, "creator")) {
                    pl.creator = jsonStr(*creator, "nick");
                }
            }
            pl.trackCount = jsonUInt(data, "total_song_num", 0u);
        }
        const json* songs = jsonArr(data, "songlist");
        if (!songs || songs->empty()) break;
        for (const auto& item : *songs) {
            pl.tracks.push_back(parseQqSong(item));
        }
        if (pl.coverUrl.empty() && !pl.tracks.empty()) {
            pl.coverUrl = pl.tracks.front().coverUrl;
        }
        int hasMore = jsonInt(data, "hasmore", 0);
        if (hasMore == 0 || songs->size() < 100 || (pl.trackCount > 0 && pl.tracks.size() >= pl.trackCount)) {
            break;
        }
    }

    if (pl.trackCount == 0) pl.trackCount = pl.tracks.size();
    return pl;
}

std::optional<Playlist> QqDirectSource::readUniformDiss(long long disstid, const std::string& fallbackName) {
    if (disstid <= 0) return std::nullopt;
    json param = {
        {"disstid", disstid},
        {"userinfo", 1},
        {"tag", 1},
        {"orderlist", 1},
        {"song_begin", 0},
        {"song_num", 150},
        {"onlysonglist", 0},
        {"enc_host_uin", ""},
    };
    auto res = callAndroidMusicu("music.srfDissInfo.aiDissInfo", "uniform_get_Dissinfo", param.dump(), true);
    if (!res.ok) return std::nullopt;

    auto data = json::parse(res.dataJson, nullptr, false);
    Playlist pl;
    pl.source = SourceId::QQ;
    pl.kind = CollectionKind::CollectedPlaylist;
    pl.id = std::to_string(disstid);
    pl.name = fallbackName;
    if (const json* dirinfo = jsonObj(data, "dirinfo")) {
        std::string title = jsonStr(*dirinfo, "title");
        if (!title.empty()) pl.name = title;
        pl.description = jsonStr(*dirinfo, "desc");
        pl.coverUrl = upgradeHttps(jsonStr(*dirinfo, "picurl"));
        if (const json* creator = jsonObj(*dirinfo, "creator")) {
            pl.creator = jsonStr(*creator, "nick");
        }
    }
    if (const json* songs = jsonArr(data, "songlist")) {
        pl.tracks.reserve(songs->size());
        for (const auto& item : *songs) {
            pl.tracks.push_back(parseQqSong(item));
        }
    }
    if (pl.coverUrl.empty() && !pl.tracks.empty()) {
        pl.coverUrl = pl.tracks.front().coverUrl;
    }
    pl.trackCount = jsonUInt(data, "total_song_num", static_cast<std::uint32_t>(pl.tracks.size()));
    return pl;
}

std::optional<Playlist> QqDirectSource::getCollectionDetail(const Playlist& collection) {
    if (collection.kind == CollectionKind::Album) {
        return getAlbumDetail(collection.id);
    }
    if (collection.kind == CollectionKind::DailyRecommend) {
        Playlist pl = collection;
        pl.tracks = getDailyRecommend();
        pl.trackCount = pl.tracks.size();
        if (pl.coverUrl.empty() && !pl.tracks.empty()) pl.coverUrl = pl.tracks.front().coverUrl;
        return pl;
    }
    if (collection.isLiked || collection.dirId == kQqLikedDirId) {
        if (auto res = readOwnedOrLikedDiss(0, kQqLikedDirId, collection.name.empty() ? "我喜欢" : collection.name)) {
            return res;
        }
        // Fallback to uniform_get_Dissinfo if user pasted manual cookie with tid but no encryptUin
        long long tid = std::strtoll(collection.id.c_str(), nullptr, 10);
        if (tid > 0) return readUniformDiss(tid, collection.name);
        return std::nullopt;
    }
    if (collection.isOwned && collection.dirId > 0) {
        long long tid = std::strtoll(collection.id.c_str(), nullptr, 10);
        if (auto res = readOwnedOrLikedDiss(tid, collection.dirId, collection.name)) {
            return res;
        }
        if (tid > 0) return readUniformDiss(tid, collection.name);
        return std::nullopt;
    }
    return getPlaylistDetail(collection.id);
}

std::optional<Playlist> QqDirectSource::getPlaylistDetail(const std::string& playlistId) {
    if (playlistId.empty()) return std::nullopt;

    if (playlistId == "liked:201" || playlistId == "dir:201") {
        return readOwnedOrLikedDiss(0, kQqLikedDirId, "我喜欢");
    }

    const bool isToplist = (playlistId.rfind("toplist:", 0) == 0) ||
                           (playlistId.size() <= 4 && std::all_of(playlistId.begin(), playlistId.end(),
                                                                  [](unsigned char c) { return std::isdigit(c); }));
    if (isToplist) {
        std::string rawId = (playlistId.rfind("toplist:", 0) == 0) ? playlistId.substr(8) : playlistId;
        int topId = std::atoi(rawId.c_str());
        json payload = {
            {"comm", {{"ct", 24}, {"cv", 0}}},
            {"toplist", {
                {"module", "musicToplist.ToplistInfoServer"},
                {"method", "GetDetail"},
                {"param", {{"topid", topId}, {"offset", 0}, {"num", 80}}},
            }},
        };
        auto resp = postRawMusicu(payload.dump(), kWebPlayerUserAgent, false);
        if (!resp.ok()) return std::nullopt;

        auto root = json::parse(resp.body, nullptr, false);
        const json* toplist = jsonObj(root, "toplist");
        const json* data = toplist ? jsonObj(*toplist, "data") : nullptr;
        if (!data) return std::nullopt;

        Playlist pl;
        pl.source = SourceId::QQ;
        pl.kind = CollectionKind::Chart;
        pl.id = playlistId;
        if (const json* meta = jsonObj(*data, "data")) {
            pl.name = jsonStr(*meta, "title", "QQ 榜单");
            pl.description = jsonStr(*meta, "intro");
            pl.coverUrl = upgradeHttps(jsonStr(*meta, "frontPicUrl"));
            if (pl.coverUrl.empty()) pl.coverUrl = upgradeHttps(jsonStr(*meta, "headPicUrl"));
        }
        if (const json* songs = jsonArr(*data, "songInfoList")) {
            for (const auto& item : *songs) {
                pl.tracks.push_back(parseQqSong(item));
            }
        }
        pl.trackCount = pl.tracks.size();
        return pl;
    }

    std::string rawId = (playlistId.rfind("diss:", 0) == 0) ? playlistId.substr(5) : playlistId;
    long long disstid = std::strtoll(rawId.c_str(), nullptr, 10);
    return readUniformDiss(disstid, "QQ 歌单");
}

std::vector<Track> QqDirectSource::searchTracks(const std::string& keyword, int limit) {
    std::vector<Track> out;
    if (keyword.empty()) return out;

    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
    }

    json param = {
        {"grp", 1},
        {"num_per_page", limit},
        {"page_num", 1},
        {"query", keyword},
        {"search_type", 0},
    };

    if (cred.valid()) {
        auto res = callAndroidMusicu("music.search.SearchCgiService", "DoSearchForQQMusicMobile", param.dump(), true);
        if (res.ok) {
            auto data = json::parse(res.dataJson, nullptr, false);
            const json* body = jsonObj(data, "body");
            const json* list = body ? jsonArr(*body, "item_song") : nullptr;
            if (!list) {
                const json* song = body ? jsonObj(*body, "song") : nullptr;
                list = song ? jsonArr(*song, "list") : nullptr;
            }
            if (list) {
                for (const auto& item : *list) out.push_back(parseQqSong(item));
                if (!out.empty()) return out;
            }
        }
    }

    // Lite anonymous fallback (from qq-music-api clientProfiles.js LITE_ANONYMOUS_COMM)
    json payload = {
        {"comm", {
            {"ct", 11},
            {"cv", "1003006"},
            {"v", "1003006"},
            {"tmeAppID", "qqmusiclight"},
            {"nettype", "NETWORK_WIFI"},
            {"udid", "0"},
            {"uid", "0"},
        }},
        {"req", {
            {"method", "DoSearchForQQMusicDesktop"},
            {"module", "music.search.SearchCgiService"},
            {"param", param},
        }},
    };
    HttpRequest req;
    req.method = "POST";
    req.url = kQqMusicuUrl;
    req.body = payload.dump();
    req.cookie = "tmeLoginType=-1";
    req.headers["Content-Type"] = "application/json; charset=UTF-8";
    req.headers["User-Agent"] = "okhttp/3.14.9";
    req.headers["Referer"] = "https://y.qq.com/";
    auto resp = http_->send(req);
    if (!resp.ok()) return out;

    auto root = json::parse(resp.body, nullptr, false);
    const json* reqObj = jsonObj(root, "req");
    const json* data = reqObj ? jsonObj(*reqObj, "data") : nullptr;
    const json* body = data ? jsonObj(*data, "body") : nullptr;
    const json* song = body ? jsonObj(*body, "song") : nullptr;
    const json* list = song ? jsonArr(*song, "list") : nullptr;
    if (list) {
        for (const auto& item : *list) out.push_back(parseQqSong(item));
    }
    return out;
}

StreamInfo QqDirectSource::resolveStream(const Track& track, AudioQuality preferred) {
    StreamInfo info;
    if (track.extraMid.empty()) {
        info.error = "缺少 QQ songmid";
        return info;
    }

    // Proactively keep musickey fresh within 6 hours of expiry before calling UrlGetVkey
    ensureSessionFresh(false);

    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
    }
    const bool loggedIn = cred.valid();
    const std::string mediaSeg = track.mediaMid.empty() ? track.extraMid : track.mediaMid;
    const std::string guid = randomHex(32);

    struct QualitySpec {
        const char* prefix;
        const char* ext;
        const char* format;
        AudioQuality quality;
        int kbps;
    };

    std::vector<QualitySpec> candidates;
    if (loggedIn) {
        if (preferred >= AudioQuality::Lossless) {
            candidates.push_back({"F000", ".flac", "flac", AudioQuality::Lossless, 950});
        }
        if (preferred >= AudioQuality::ExHigh) {
            candidates.push_back({"M800", ".mp3", "mp3", AudioQuality::ExHigh, 320});
        }
        candidates.push_back({"M500", ".mp3", "mp3", AudioQuality::Standard, 128});
    }
    candidates.push_back({"C400", ".m4a", "m4a", AudioQuality::Standard, 128});

    auto extractStreamFromData = [&](const std::string& dataJson, const QualitySpec& spec, bool isTrial) -> bool {
        auto data = json::parse(dataJson, nullptr, false);
        const json* midurlinfo = jsonArr(data, "midurlinfo");
        if (!midurlinfo || midurlinfo->empty()) return false;
        std::string purl = jsonStr((*midurlinfo)[0], "purl");
        if (purl.empty()) return false;

        std::string sip = kPreferredStreamDomain;
        if (const json* sipArr = jsonArr(data, "sip")) {
            for (const auto& s : *sipArr) {
                if (s.is_string() && !s.get<std::string>().empty()) {
                    std::string cand = s.get<std::string>();
                    if (cand.rfind("http://ws", 0) != 0) {
                        sip = upgradeHttps(cand);
                        break;
                    }
                    sip = upgradeHttps(cand);
                }
            }
        }
        info.url = sip + purl;
        info.format = spec.format;
        info.bitrateKbps = spec.kbps;
        info.actualQuality = spec.quality;
        info.isTrial = isTrial;
        info.headers.emplace_back("Referer", "https://y.qq.com/");
        return true;
    };

    auto tryFullCandidates = [&](const QqCredential& activeCred) -> bool {
        const bool isSigned = activeCred.valid();
        for (const auto& spec : candidates) {
            // Exact qq-music-api playbackFiles.js rule: TWO-SEGMENT filename (prefix + songmid + mediaMid + ext)
            const std::string filename = std::string(spec.prefix) + track.extraMid + mediaSeg + spec.ext;

            if (isSigned) {
                // 1. Primary: Android UrlGetVkey
                json param = {
                    {"filename", json::array({filename})},
                    {"guid", guid},
                    {"songmid", json::array({track.extraMid})},
                    {"songtype", json::array({0})},
                    {"uin", activeCred.strMusicId},
                    {"ctx", 0},
                };
                auto res = callAndroidMusicu("music.vkey.GetVkey", "UrlGetVkey", param.dump(), true);
                if (res.ok && extractStreamFromData(res.dataJson, spec, false)) {
                    return true;
                }

                // 2. Fallback: Official WebPlayer identity (unlocks tracks blocked on Android identity!)
                json webParam = {
                    {"filename", json::array({filename})},
                    {"guid", guid},
                    {"songmid", json::array({track.extraMid})},
                    {"songtype", json::array({0})},
                    {"uin", activeCred.strMusicId},
                    {"loginflag", 1},
                    {"platform", "20"},
                };
                auto webRes = callWebPlayerMusicu("music.vkey.GetVkey", "UrlGetVkey", webParam.dump());
                if (webRes.ok && extractStreamFromData(webRes.dataJson, spec, false)) {
                    return true;
                }
            } else {
                json payload = {
                    {"comm", {{"ct", 24}, {"cv", 0}, {"uin", "0"}}},
                    {"req_0", {
                        {"module", "vkey.GetVkeyServer"},
                        {"method", "CgiGetVkey"},
                        {"param", {
                            {"guid", guid},
                            {"filename", json::array({filename})},
                            {"songmid", json::array({track.extraMid})},
                            {"songtype", json::array({0})},
                            {"uin", "0"},
                            {"loginflag", 1},
                            {"platform", "20"},
                        }},
                    }},
                };
                auto resp = postRawMusicu(payload.dump(), kWebPlayerUserAgent, false);
                if (resp.ok()) {
                    auto root = json::parse(resp.body, nullptr, false);
                    const json* req0 = jsonObj(root, "req_0");
                    const json* data = req0 ? jsonObj(*req0, "data") : nullptr;
                    if (data && extractStreamFromData(data->dump(), spec, false)) {
                        return true;
                    }
                }
            }
        }
        return false;
    };

    if (tryFullCandidates(cred)) {
        return info;
    }

    // All full qualities returned empty purl while signed in: BEFORE dropping to the 60-second RS02 trial clip,
    // force a silent musickey rotation and retry full playback once (also updates `authExpired_` if expired!).
    if (loggedIn) {
        if (ensureSessionFresh(true)) {
            QqCredential refreshed;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                refreshed = cred_;
            }
            if (tryFullCandidates(refreshed)) {
                return info;
            }
        } else {
            refreshAccount();
        }
    }

    // 3. Final fallback for signed-in accounts on VIP-only tracks: 60s preview RS02{mediaMid}.mp3
    if (loggedIn && !track.mediaMid.empty()) {
        const QualitySpec previewSpec{"RS02", ".mp3", "mp3", AudioQuality::Standard, 128};
        const std::string previewFile = "RS02" + track.mediaMid + ".mp3";
        json param = {
            {"filename", json::array({previewFile})},
            {"guid", guid},
            {"songmid", json::array({track.extraMid})},
            {"songtype", json::array({0})},
            {"uin", cred.strMusicId},
            {"ctx", 0},
        };
        auto res = callAndroidMusicu("music.vkey.GetVkey", "UrlGetVkey", param.dump(), true);
        if (res.ok && extractStreamFromData(res.dataJson, previewSpec, true)) {
            return info;
        }
    }

    const AccountProfile acc = getAccount();
    info.error = acc.authExpired
        ? "QQ 音乐登录已过期，请在设置页重新扫码登录"
        : (loggedIn
            ? "QQ 音乐未能获取音频流（可能需要绿钻会员或版权受限）"
            : "QQ 音乐需登录后播放（请在右下角或设置页扫码登录）");
    return info;
}

std::optional<LyricDocument> QqDirectSource::fetchLyrics(const Track& track) {
    if (track.extraMid.empty() && track.id.empty()) return std::nullopt;
    json payload = {
        {"comm", {{"ct", "19"}, {"cv", "1859"}}},
        {"lyric", {
            {"module", "music.musichallSong.PlayLyricInfo"},
            {"method", "GetPlayLyricInfo"},
            {"param", {
                {"songMID", track.extraMid},
                {"songID", std::strtoll(track.id.c_str(), nullptr, 10)},
                {"trans", 1},
                {"roma", 1},
            }},
        }},
    };

    auto resp = postRawMusicu(payload.dump(), kWebPlayerUserAgent, false);
    if (!resp.ok()) return std::nullopt;

    auto root = json::parse(resp.body, nullptr, false);
    const json* lyricObj = jsonObj(root, "lyric");
    const json* data = lyricObj ? jsonObj(*lyricObj, "data") : nullptr;
    if (!data) return std::nullopt;

    auto decodeField = [](const std::string& b64) -> std::string {
        if (b64.empty()) return {};
        auto bytes = base64Decode(b64);
        return std::string(bytes.begin(), bytes.end());
    };

    std::string mainLrc = decodeField(jsonStr(*data, "lyric"));
    std::string transLrc = decodeField(jsonStr(*data, "trans"));
    std::string romaLrc = decodeField(jsonStr(*data, "roma"));
    if (mainLrc.empty()) return std::nullopt;

    LyricDocument doc = LyricParser::parseAuto(mainLrc, transLrc, romaLrc, "QQ 音乐歌词");
    if (doc.lines.empty()) return std::nullopt;
    return doc;
}

AccountProfile QqDirectSource::getAccount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return account_;
}

bool QqDirectSource::ensureSessionFresh(bool force) {
    if (!http_) return false;
    QqCredential cred;
    const std::int64_t now = nowSeconds();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
        if (!cred.valid()) return false;
        if (!force) {
            if (lastRefreshCheckSec_ > 0 && (now - lastRefreshCheckSec_) < 30 * 60) {
                return false;
            }
            const std::int64_t ttl = (cred.keyExpiresIn > 0) ? cred.keyExpiresIn : kQqDefaultKeyTtlSec;
            if (cred.musickeyCreateTime > 0) {
                const std::int64_t expiresAt = cred.musickeyCreateTime + ttl;
                if (now < expiresAt - kQqRefreshLeadSec) {
                    lastRefreshCheckSec_ = now;
                    return false; // Still > 6 hours away from expiry
                }
                if (now > expiresAt + kQqExpiredRefreshGraceSec) {
                    authExpired_ = true;
                    syncAccountProfileLocked();
                    return false;
                }
            }
            lastRefreshCheckSec_ = now;
        } else {
            lastRefreshCheckSec_ = now;
        }
    }

    if (!cred.canSilentRefresh()) {
        return false;
    }

    const std::string oldKey = cred.musickey;
    json refParam = {
        {"openid", cred.openid},
        {"refresh_token", cred.refreshToken},
        {"str_musicid", cred.strMusicId},
        {"musickey", cred.musickey},
        {"unionid", cred.unionid},
        {"refresh_key", cred.refreshKey},
        {"loginMode", 2},
    };
    const long long numMusicId = std::strtoll(
        (cred.rawMusicId.empty() ? cred.strMusicId : cred.rawMusicId).c_str(), nullptr, 10);
    if (numMusicId > 0) {
        refParam["musicid"] = numMusicId;
    }

    auto refRes = callAndroidMusicu("music.login.LoginServer", "Login", refParam.dump(), true, cred.loginType);
    if (refRes.ok && parseCredentialResponse(refRes.dataJson, cred.loginType, cred.nickname)) {
        std::string newKey;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            authExpired_ = false;
            newKey = cred_.musickey;
            syncAccountProfileLocked();
        }
        if (newKey != oldKey) {
            notifyCredentialUpdated();
        }
        return true;
    }
    return false;
}

bool QqDirectSource::refreshAccount() {
    QqCredential cred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred = cred_;
    }
    if (!http_ || !cred.valid()) {
        std::lock_guard<std::mutex> lock(mutex_);
        authExpired_ = false;
        syncAccountProfileLocked();
        return false;
    }

    auto res = callAndroidMusicu("music.UserInfo.userInfoServer", "GetLoginUserInfo", "{}", true);
    const bool authErr = !res.ok && (isCredentialSafetyCode(res.globalCode) || isCredentialSafetyCode(res.upstreamCode));
    if (authErr && ensureSessionFresh(true)) {
        res = callAndroidMusicu("music.UserInfo.userInfoServer", "GetLoginUserInfo", "{}", true);
    }

    if (res.ok) {
        auto data = json::parse(res.dataJson, nullptr, false);
        const json* info = jsonObj(data, "info");
        std::string nick = info ? jsonStr(*info, "nick") : std::string();
        if (nick.empty() && info) nick = jsonStr(*info, "nickname");
        if (nick.empty()) nick = jsonStr(data, "nick");
        if (nick.empty()) nick = jsonStr(data, "nickname");
        std::string logo = info ? extractAvatarUrl(*info) : std::string();
        if (logo.empty()) logo = extractAvatarUrl(data);

        // Opportunistically rotate musickey if within 6h of expiry even while GetLoginUserInfo still succeeds
        ensureSessionFresh(false);

        std::lock_guard<std::mutex> lock(mutex_);
        authExpired_ = false;
        if (!nick.empty()) cred_.nickname = nick;
        if (!logo.empty()) cred_.avatarUrl = logo;
        syncAccountProfileLocked();
        return true;
    }

    // Explicit auth failure (code 1000/2000/104400/104401) -> mark session expired instead of faking "已登录"!
    // Keep offline/transient network timeout non-destructive so boot without Wi-Fi doesn't wipe login display.
    const bool stillAuthErr = isCredentialSafetyCode(res.globalCode) || isCredentialSafetyCode(res.upstreamCode);
    std::lock_guard<std::mutex> lock(mutex_);
    if (stillAuthErr) {
        authExpired_ = true;
    }
    syncAccountProfileLocked();
    return !authExpired_ && cred_.valid();
}

bool QqDirectSource::parseCredentialResponse(const std::string& dataJson, int defaultLoginType, const std::string& fallbackNickname) {
    auto data = json::parse(dataJson, nullptr, false);
    if (data.is_discarded() || !data.is_object()) return false;

    const std::string strId = jsonIdStr(data, "str_musicid");
    const std::string rawId = jsonIdStr(data, "musicid");
    const std::string canonical = pickCanonicalMusicId(strId, rawId);
    std::string musickey = jsonStr(data, "musickey");
    if (musickey.empty()) musickey = jsonStr(data, "authst");
    if (musickey.empty()) musickey = jsonStr(data, "qqmusic_key");
    if (canonical.empty() || canonical == "0" || musickey.empty()) return false;

    const std::int64_t now = nowSeconds();
    std::int64_t createSec = static_cast<std::int64_t>(jsonDouble(data, "musickeyCreateTime", 0.0));
    if (createSec > 4000000000LL) createSec /= 1000LL; // Normalize ms -> sec
    if (createSec <= 0) createSec = now;

    std::int64_t expIn = static_cast<std::int64_t>(jsonDouble(data, "keyExpiresIn", 0.0));
    if (expIn <= 0) {
        std::int64_t expiredAt = static_cast<std::int64_t>(jsonDouble(data, "expired_at", 0.0));
        if (expiredAt > 4000000000LL) expiredAt /= 1000LL;
        if (expiredAt > now + 60) {
            expIn = expiredAt - createSec;
        }
    }
    if (expIn <= 0) expIn = kQqDefaultKeyTtlSec;

    std::lock_guard<std::mutex> lock(mutex_);
    cred_.strMusicId = canonical;
    cred_.rawMusicId = rawId.empty() ? canonical : rawId;
    cred_.musickey = musickey;
    cred_.musickeyCreateTime = createSec;
    cred_.keyExpiresIn = expIn;
    authExpired_ = false;
    std::string encUin = jsonStr(data, "encryptUin");
    if (encUin.empty()) encUin = jsonStr(data, "euin");
    if (!encUin.empty()) cred_.encryptUin = encUin;
    if (std::string v = jsonStr(data, "openid"); !v.empty()) cred_.openid = v;
    if (std::string v = jsonStr(data, "unionid"); !v.empty()) cred_.unionid = v;
    if (std::string v = jsonStr(data, "refresh_key"); !v.empty()) cred_.refreshKey = v;
    if (std::string v = jsonStr(data, "refresh_token"); !v.empty()) cred_.refreshToken = v;
    int lt = jsonInt(data, "loginType", 0);
    cred_.loginType = (lt > 0) ? lt : defaultLoginType;
    std::string nick = jsonStr(data, "nick");
    if (nick.empty()) nick = jsonStr(data, "nickname");
    if (nick.empty()) nick = fallbackNickname;
    if (!nick.empty()) cred_.nickname = nick;
    if (std::string logo = extractAvatarUrl(data); !logo.empty()) cred_.avatarUrl = logo;
    syncAccountProfileLocked();
    return true;
}

void QqDirectSource::setAuthCookie(const std::string& cookie) {
    if (cookie.empty()) return;

    // 1. Full FoliaNX JSON credential + Android device bundle (preserves encryptUin, str_musicid, QIMEI)
    if (cookie.front() == '{') {
        auto j = json::parse(cookie, nullptr, false);
        if (!j.is_discarded() && j.is_object()) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (const json* dev = jsonObj(j, "device")) {
                    if (std::string v = jsonStr(*dev, "openUdid"); !v.empty()) device_.openUdid = v;
                    if (std::string v = jsonStr(*dev, "androidId"); !v.empty()) device_.androidId = v;
                    if (std::string v = jsonStr(*dev, "imei"); !v.empty()) device_.imei = v;
                    if (std::string v = jsonStr(*dev, "fingerprint"); !v.empty()) device_.fingerprint = v;
                    if (std::string v = jsonStr(*dev, "procVersion"); !v.empty()) device_.procVersion = v;
                    if (std::string v = jsonStr(*dev, "qimei"); !v.empty()) device_.qimei = v;
                    if (std::string v = jsonStr(*dev, "qimei36"); !v.empty()) device_.qimei36 = v;
                    device_.qimeiSavedAtSec = static_cast<std::int64_t>(jsonDouble(*dev, "qimeiSavedAtSec", 0.0));
                }
                cred_.strMusicId = pickCanonicalMusicId(jsonStr(j, "str_musicid"), jsonStr(j, "musicid"));
                cred_.rawMusicId = jsonStr(j, "musicid");
                cred_.musickey = jsonStr(j, "musickey");
                cred_.encryptUin = jsonStr(j, "encryptUin");
                cred_.openid = jsonStr(j, "openid");
                cred_.unionid = jsonStr(j, "unionid");
                cred_.refreshKey = jsonStr(j, "refresh_key");
                cred_.refreshToken = jsonStr(j, "refresh_token");
                cred_.musickeyCreateTime = static_cast<std::int64_t>(jsonDouble(j, "musickeyCreateTime", 0.0));
                cred_.keyExpiresIn = static_cast<std::int64_t>(jsonDouble(j, "keyExpiresIn", 0.0));
                cred_.loginType = jsonInt(j, "loginType", 2);
                cred_.nickname = jsonStr(j, "nickname");
                cred_.avatarUrl = jsonStr(j, "avatarUrl");
                authExpired_ = false;
                lastRefreshCheckSec_ = 0;
                syncAccountProfileLocked();
            }
            refreshAccount();
            return;
        }
    }

    // 2. Manual pasted Cookie string ("uin=...; qm_keyst=...; euin=...")
    std::string uin = extractCookieValue(cookie, "str_musicid");
    if (uin.empty()) uin = extractCookieValue(cookie, "uin");
    if (uin.empty()) uin = extractCookieValue(cookie, "p_uin");
    if (uin.empty()) uin = extractCookieValue(cookie, "wxuin");
    if (uin.empty()) uin = extractCookieValue(cookie, "musicid");
    uin = stripLeadingOAndZeros(uin);

    std::string key = extractCookieValue(cookie, "qm_keyst");
    if (key.empty()) key = extractCookieValue(cookie, "qqmusic_key");
    if (key.empty()) key = extractCookieValue(cookie, "musickey");
    if (key.empty()) key = extractCookieValue(cookie, "authst");

    std::string encUin = extractCookieValue(cookie, "encryptUin");
    if (encUin.empty()) encUin = extractCookieValue(cookie, "euin");

    int loginType = 2;
    if (std::string lt = extractCookieValue(cookie, "tmeLoginType"); !lt.empty()) {
        loginType = std::atoi(lt.c_str());
    } else if (!extractCookieValue(cookie, "wxuin").empty()) {
        loginType = 1;
    }

    if (uin.empty() || key.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cred_ = QqCredential{};
        cred_.strMusicId = uin;
        cred_.rawMusicId = uin;
        cred_.musickey = key;
        cred_.encryptUin = encUin;
        cred_.loginType = (loginType == 1) ? 1 : 2;
        syncAccountProfileLocked();
    }
    refreshAccount();
}

std::string QqDirectSource::getAuthCookie() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!cred_.valid()) return {};
    json j = {
        {"str_musicid", cred_.strMusicId},
        {"musicid", cred_.rawMusicId},
        {"musickey", cred_.musickey},
        {"encryptUin", cred_.encryptUin},
        {"openid", cred_.openid},
        {"unionid", cred_.unionid},
        {"refresh_key", cred_.refreshKey},
        {"refresh_token", cred_.refreshToken},
        {"musickeyCreateTime", cred_.musickeyCreateTime},
        {"keyExpiresIn", cred_.keyExpiresIn},
        {"loginType", cred_.loginType},
        {"nickname", cred_.nickname},
        {"avatarUrl", cred_.avatarUrl},
        {"device", {
            {"openUdid", device_.openUdid},
            {"androidId", device_.androidId},
            {"imei", device_.imei},
            {"fingerprint", device_.fingerprint},
            {"procVersion", device_.procVersion},
            {"qimei", device_.qimei},
            {"qimei36", device_.qimei36},
            {"qimeiSavedAtSec", device_.qimeiSavedAtSec},
        }},
    };
    return j.dump();
}

void QqDirectSource::logout() {
    std::lock_guard<std::mutex> lock(mutex_);
    cred_ = QqCredential{};
    authExpired_ = false;
    lastRefreshCheckSec_ = 0;
    wxLastErrcode_ = 0;
    account_ = AccountProfile{};
    account_.source = SourceId::QQ;
    account_.statusText = "已退出登录";
}

bool QqDirectSource::exchangeQqAuthCode(const std::string& code, const std::string& fallbackNickname) {
    if (code.empty() || !http_) return false;
    // Exact ptlogin.js step: QQConnectLogin.LoginServer / QQLogin
    json payload = {
        {"comm", {
            {"g_tk", 5381},
            {"platform", "yqq"},
            {"ct", 24},
            {"cv", 0},
        }},
        {"req", {
            {"module", "QQConnectLogin.LoginServer"},
            {"method", "QQLogin"},
            {"param", {{"code", code}}},
        }},
    };

    HttpRequest req;
    req.method = "POST";
    req.url = kQqMusicuUrl;
    req.body = payload.dump();
    req.headers["Content-Type"] = "application/x-www-form-urlencoded";
    req.headers["User-Agent"] = kWebPlayerUserAgent;
    req.headers["Referer"] = "https://y.qq.com/";
    auto resp = http_->send(req);
    if (!resp.ok()) return false;

    auto root = json::parse(resp.body, nullptr, false);
    const json* reqObj = jsonObj(root, "req");
    const json* data = reqObj ? jsonObj(*reqObj, "data") : nullptr;
    if (!data) return false;

    if (!parseCredentialResponse(data->dump(), 2, fallbackNickname)) return false;
    refreshAccount();
    return true;
}

bool QqDirectSource::exchangeWechatAuthCode(const std::string& code) {
    if (code.empty() || !http_) return false;
    // Exact credentialWire.js exchangeWechatCredential: callAndroidMusicu with tmeLoginType = 1
    json param = {
        {"code", code},
        {"strAppid", kQqWxAppId},
    };
    auto res = callAndroidMusicu("music.login.LoginServer", "Login", param.dump(), false, 1);
    if (!res.ok) return false;

    if (!parseCredentialResponse(res.dataJson, 1, "")) return false;
    refreshAccount();
    return true;
}

QrLoginSession QqDirectSource::beginQqQrLogin() {
    QrLoginSession session;
    session.provider = QrLoginProvider::QqMobile;
    if (!http_) {
        session.status = QrLoginStatus::Error;
        session.message = "HTTP 客户端未初始化";
        return session;
    }

    // Exact ptlogin.js createPtloginQr
    HttpRequest req;
    req.url = std::string(kPtloginHost) + "/ssl/ptqrshow"
              "?appid=716027609&e=2&l=M&s=3&d=72&v=4&t=0." + std::to_string(nowMillis() % 1000000) +
              "&daid=383&pt_3rd_aid=100497308&u1=" + urlEncode(kLoginJumpUrl);
    req.headers["Referer"] = "https://xui.ptlogin2.qq.com/";
    auto resp = http_->send(req);
    if (!resp.ok() || resp.body.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "获取 QQ 二维码失败: " + resp.error;
        return session;
    }

    std::string qrsig = extractSetCookieValue(resp.setCookies, "qrsig", "ptlogin2.qq.com");
    if (qrsig.empty()) qrsig = extractSetCookieValue(resp.setCookies, "qrsig");
    if (qrsig.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "QQ 登录接口未返回 qrsig";
        return session;
    }

    session.key = qrsig;
    session.qrImageBytes.assign(resp.body.begin(), resp.body.end());
    session.status = QrLoginStatus::WaitingScan;
    session.message = "请使用手机 QQ 扫码登录 QQ 音乐";
    return session;
}

QrLoginSession QqDirectSource::pollQqQrLogin(const std::string& qrsig) {
    QrLoginSession session;
    session.provider = QrLoginProvider::QqMobile;
    session.key = qrsig;
    if (!http_ || qrsig.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "无效 QQ 二维码会话";
        return session;
    }

    const std::uint32_t token = hash33(qrsig, 0);
    HttpRequest req;
    req.url = std::string(kPtloginHost) + "/ssl/ptqrlogin"
              "?u1=" + urlEncode(kLoginJumpUrl) +
              "&from_ui=1&aid=716027609&daid=383&pt_3rd_aid=100497308"
              "&ptqrtoken=" + std::to_string(token);
    req.cookie = "qrsig=" + qrsig;
    req.headers["Referer"] = "https://xui.ptlogin2.qq.com/";
    req.timeoutMs = 8000;

    auto resp = http_->send(req);
    if (!resp.ok()) {
        session.status = QrLoginStatus::WaitingScan;
        session.message = "网络波动，继续等待 QQ 扫码...";
        return session;
    }

    auto args = parsePtuiCbArgs(resp.body);
    if (args.empty()) {
        session.status = QrLoginStatus::WaitingScan;
        session.message = "等待手机 QQ 扫码...";
        return session;
    }

    const std::string& code = args[0];
    const std::string redirectUrl = (args.size() > 2) ? args[2] : std::string();
    const std::string nick = (args.size() > 5) ? args[5] : std::string();
    session.nickname = nick;

    if (code == "66") {
        session.status = QrLoginStatus::WaitingScan;
        session.message = "请使用手机 QQ 扫码登录 QQ 音乐";
        return session;
    }
    if (code == "67") {
        session.status = QrLoginStatus::WaitingConfirm;
        session.message = "已扫码，请在手机 QQ 点击确认授权";
        return session;
    }
    if (code == "65") {
        session.status = QrLoginStatus::Expired;
        session.message = "QQ 二维码已过期，请重新获取";
        return session;
    }
    if (code == "68") {
        session.status = QrLoginStatus::Error;
        session.message = "已取消 QQ 登录授权";
        return session;
    }
    if (code != "0" || redirectUrl.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = (args.size() > 4 && !args[4].empty()) ? args[4] : "QQ 登录状态异常";
        return session;
    }

    // Exact ptlogin.js exchangePtloginCredential flow:
    // 1. GET check_sig (no auto-redirect) -> collect graph.qq.com cookies: p_uin, p_skey, pt_oauth_token
    HttpRequest sigReq;
    sigReq.url = redirectUrl;
    sigReq.followRedirects = false;
    sigReq.headers["Referer"] = "https://xui.ptlogin2.qq.com/";
    auto sigResp = http_->send(sigReq);

    std::string pUin = extractSetCookieValue(sigResp.setCookies, "p_uin", "graph.qq.com");
    std::string pSkey = extractSetCookieValue(sigResp.setCookies, "p_skey", "graph.qq.com");
    std::string oauthTok = extractSetCookieValue(sigResp.setCookies, "pt_oauth_token", "graph.qq.com");
    if (pUin.empty()) pUin = extractSetCookieValue(sigResp.setCookies, "p_uin");
    if (pSkey.empty()) pSkey = extractSetCookieValue(sigResp.setCookies, "p_skey");
    if (oauthTok.empty()) oauthTok = extractSetCookieValue(sigResp.setCookies, "pt_oauth_token");

    if (pUin.empty() || pSkey.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "QQ check_sig 未返回 graph.qq.com Cookie";
        return session;
    }

    std::string graphCookie = "p_uin=" + pUin + "; p_skey=" + pSkey;
    if (!oauthTok.empty()) graphCookie += "; pt_oauth_token=" + oauthTok;

    // 2. Visit login_jump as in ptlogin.js
    if (auto locIt = sigResp.headers.find("location"); locIt != sigResp.headers.end() && !locIt->second.empty()) {
        HttpRequest jumpReq;
        jumpReq.url = locIt->second;
        jumpReq.followRedirects = false;
        http_->send(jumpReq);
    }

    // 3. POST graph.qq.com/oauth2.0/authorize with exact scope & random state
    const std::string state = randomHex(32);
    const std::uint32_t gTk = hash33(pSkey, 5381);
    HttpRequest oauthReq;
    oauthReq.method = "POST";
    oauthReq.url = kQqAuthorizeUrl;
    oauthReq.cookie = graphCookie;
    oauthReq.followRedirects = false;
    oauthReq.headers["Content-Type"] = "application/x-www-form-urlencoded";
    oauthReq.body =
        "response_type=code&client_id=100497308"
        "&redirect_uri=" + urlEncode(kQqRedirectUri) +
        "&scope=" + urlEncode("get_user_info,get_app_friends") +
        "&state=" + state +
        "&switch=&from_ptlogin=1&src=1&update_auth=1&openapi=1010_1030"
        "&g_tk=" + std::to_string(gTk) +
        "&auth_time=" + std::to_string(nowMillis()) +
        "&ui=" + randomUuid();

    auto oauthResp = http_->send(oauthReq);
    std::string loc;
    if (auto it = oauthResp.headers.find("location"); it != oauthResp.headers.end()) loc = it->second;

    std::string oauthCode = extractQueryParam(loc, "code");
    if (oauthCode.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "QQ OAuth 授权码获取失败，可改用微信扫码";
        return session;
    }

    // 4. Exchange OAuth code for full QQ Music credential (including encryptUin!)
    if (exchangeQqAuthCode(oauthCode, nick)) {
        session.status = QrLoginStatus::Authorized;
        session.message = "QQ 音乐登录成功";
        session.cookie = getAuthCookie();
        session.nickname = getAccount().nickname;
    } else {
        session.status = QrLoginStatus::Error;
        session.message = "QQ 音乐凭据换取失败，请重试";
    }
    return session;
}

QrLoginSession QqDirectSource::beginWechatQrLogin() {
    QrLoginSession session;
    session.provider = QrLoginProvider::QqWechat;
    if (!http_) {
        session.status = QrLoginStatus::Error;
        session.message = "HTTP 客户端未初始化";
        return session;
    }
    wxLastErrcode_ = 0;

    HttpRequest pageReq;
    pageReq.url =
        "https://open.weixin.qq.com/connect/qrconnect"
        "?appid=" + std::string(kQqWxAppId) +
        "&redirect_uri=" + urlEncode(kQqWxRedirectUri) +
        "&response_type=code&scope=snsapi_login&state=STATE"
        "&href=" + urlEncode("https://y.qq.com/mediastyle/music_v17/src/css/popup_wechat.css#wechat_redirect");
    auto pageResp = http_->send(pageReq);
    if (!pageResp.ok() || pageResp.body.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "获取微信登录页失败: " + pageResp.error;
        return session;
    }

    const std::string marker = "/connect/qrcode/";
    std::size_t pos = pageResp.body.find(marker);
    if (pos == std::string::npos) {
        session.status = QrLoginStatus::Error;
        session.message = "未能解析微信二维码 UUID";
        return session;
    }
    pos += marker.size();
    std::size_t end = pos;
    while (end < pageResp.body.size() &&
           (std::isalnum(static_cast<unsigned char>(pageResp.body[end])) ||
            pageResp.body[end] == '_' || pageResp.body[end] == '-')) {
        ++end;
    }
    std::string uuid = pageResp.body.substr(pos, end - pos);
    if (uuid.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "微信二维码 UUID 为空";
        return session;
    }

    HttpRequest imgReq;
    imgReq.url = "https://open.weixin.qq.com/connect/qrcode/" + uuid;
    imgReq.headers["Referer"] = "https://open.weixin.qq.com/connect/qrconnect";
    auto imgResp = http_->send(imgReq);
    if (!imgResp.ok() || imgResp.body.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "下载微信二维码图片失败";
        return session;
    }

    session.key = uuid;
    session.qrImageBytes.assign(imgResp.body.begin(), imgResp.body.end());
    session.status = QrLoginStatus::WaitingScan;
    session.message = "请使用手机微信扫码登录 QQ 音乐";
    return session;
}

QrLoginSession QqDirectSource::pollWechatQrLogin(const std::string& uuid) {
    QrLoginSession session;
    session.provider = QrLoginProvider::QqWechat;
    session.key = uuid;
    if (!http_ || uuid.empty()) {
        session.status = QrLoginStatus::Error;
        session.message = "无效微信二维码会话";
        return session;
    }

    HttpRequest req;
    req.url = "https://lp.open.weixin.qq.com/connect/l/qrconnect?uuid=" + urlEncode(uuid);
    if (wxLastErrcode_ > 0) {
        req.url += "&last=" + std::to_string(wxLastErrcode_);
    }
    req.url += "&_=" + std::to_string(nowMillis());
    req.headers["Referer"] = "https://open.weixin.qq.com/";
    // Match wechatLogin.js: give long-poll enough budget (~8s) so state changes return immediately
    req.timeoutMs = 8000;
    auto resp = http_->send(req);
    if (!resp.ok()) {
        session.status = (wxLastErrcode_ == 404) ? QrLoginStatus::WaitingConfirm : QrLoginStatus::WaitingScan;
        session.message = (wxLastErrcode_ == 404) ? "微信已扫码，请在手机上点击确认" : "请使用手机微信扫码登录 QQ 音乐";
        return session;
    }

    int errcode = 408;
    std::size_t ep = resp.body.find("wx_errcode=");
    if (ep != std::string::npos) {
        errcode = std::atoi(resp.body.c_str() + ep + 11);
    }
    std::string wxCode;
    std::size_t cp = resp.body.find("wx_code='");
    if (cp != std::string::npos) {
        cp += 9;
        std::size_t ce = resp.body.find('\'', cp);
        if (ce != std::string::npos) wxCode = resp.body.substr(cp, ce - cp);
    }

    if (errcode == 408) {
        session.status = QrLoginStatus::WaitingScan;
        session.message = "请使用手机微信扫码登录 QQ 音乐";
        return session;
    }
    if (errcode == 404) {
        wxLastErrcode_ = 404;
        session.status = QrLoginStatus::WaitingConfirm;
        session.message = "微信已扫码，请在手机上点击确认登录";
        return session;
    }
    if (errcode == 402) {
        session.status = QrLoginStatus::Expired;
        session.message = "微信二维码已过期，请重新获取";
        return session;
    }
    if (errcode == 403) {
        session.status = QrLoginStatus::Error;
        session.message = "已取消微信登录授权";
        return session;
    }
    if (errcode == 405 && !wxCode.empty()) {
        if (exchangeWechatAuthCode(wxCode)) {
            session.status = QrLoginStatus::Authorized;
            session.message = "微信登录 QQ 音乐成功";
            session.cookie = getAuthCookie();
            session.nickname = getAccount().nickname;
        } else {
            session.status = QrLoginStatus::Error;
            session.message = "微信换取 QQ 音乐凭据失败，请重试";
        }
        return session;
    }

    session.status = QrLoginStatus::WaitingScan;
    session.message = "等待微信扫码确认...";
    return session;
}

} // namespace folia
