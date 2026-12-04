#include "folia/lyric_parser.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

int main() {
    // 1. Standard LRC + offset + translation merge
    const std::string lrc =
        "[offset:100]\n"
        "[00:01.00]First line\n"
        "[00:04.50]Second line\n";
    const std::string trans =
        "[00:01.05]第一行\n"
        "[00:04.50]第二行\n";
    auto doc = folia::LyricParser::parseAuto(lrc, trans);
    assert(doc.lines.size() == 2);
    assert(doc.hasTranslation);
    assert(doc.lines[0].translation == "第一行");
    auto q = folia::LyricParser::queryAt(doc, 2.0);
    assert(q.activeIndex == 0);

    // 2. Netease YRC word-by-word parsing
    const std::string yrc =
        "[1000,3000](1000,1000,0)星(2000,1000,0)光(3000,1000,0)落\n";
    auto ydoc = folia::LyricParser::parseAuto(yrc);
    assert(ydoc.lines.size() == 1);
    assert(ydoc.hasWordTiming);
    assert(ydoc.lines[0].words.size() == 3);
    auto yq = folia::LyricParser::queryAt(ydoc, 2.5);
    assert(yq.activeIndex == 0);
    assert(yq.activeWordIndex == 1);
    assert(std::abs(yq.activeWordProgress - 0.5f) < 0.05f);

    // 3. AMLL TTML parsing with duet agent + translation + romanization
    const std::string ttml =
        "<tt><body><div>"
        "<p begin=\"00:10.000\" end=\"00:13.000\" ttm:agent=\"v2\">"
        "<span begin=\"00:10.000\" end=\"00:11.500\">Hello </span>"
        "<span begin=\"00:11.500\" end=\"00:13.000\">Folia</span>"
        "<span ttm:role=\"x-translation\">你好 Folia</span>"
        "<span ttm:role=\"x-roman\">he lo fo li a</span>"
        "</p></div></body></tt>";
    auto tdoc = folia::LyricParser::parseAuto(ttml);
    assert(tdoc.lines.size() == 1);
    assert(tdoc.lines[0].isDuetRight);
    assert(tdoc.lines[0].words.size() == 2);
    assert(tdoc.lines[0].translation == "你好 Folia");
    assert(tdoc.lines[0].romanization == "he lo fo li a");

    std::cout << "test_lyrics OK\n";
    return 0;
}
