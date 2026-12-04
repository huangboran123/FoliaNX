#include "folia/navidrome_source.hpp"
#include "folia/netease_source.hpp"
#include "folia/qq_source.hpp"

#include <cassert>
#include <iostream>

namespace {

class MockHttpClient final : public folia::IHttpClient {
public:
    folia::HttpResponse send(const folia::HttpRequest& req) override {
        folia::HttpResponse resp;
        resp.statusCode = 200;
        if (req.url.find("musicu.fcg") != std::string::npos) {
            resp.body = R"({"req":{"data":{"body":{"song":{"list":[{"id":1001,"mid":"001abc","name":"Night Song","interval":215,"singer":[{"name":"Artist A"}],"album":{"name":"Album X","mid":"alb1"}}]}}}}})";
        } else if (req.url.find("ping.view") != std::string::npos) {
            resp.body = R"({"subsonic-response":{"status":"ok","version":"1.16.1"}})";
        } else if (req.url.find("qrcode/unikey") != std::string::npos) {
            resp.body = R"({"code":200,"unikey":"test-key-001"})";
        } else {
            resp.body = "{}";
        }
        return resp;
    }
};

} // namespace

int main() {
    auto http = std::make_shared<MockHttpClient>();

    folia::QqDirectSource qq(http);
    auto qqHits = qq.searchTracks("Night", 5);
    assert(qqHits.size() == 1);
    assert(qqHits[0].title == "Night Song");
    assert(qqHits[0].extraMid == "001abc");

    folia::NavidromeDirectSource navi(http);
    navi.configure({"https://music.example.com", "demo", "secret"});
    assert(navi.ping());

    folia::NeteaseDirectSource ncm(http);
    auto qr = ncm.beginQrLogin();
    assert(qr.key == "test-key-001");
    assert(qr.status == folia::QrLoginStatus::WaitingScan);

    std::cout << "test_sources OK\n";
    return 0;
}
