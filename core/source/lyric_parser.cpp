#include "folia/lyric_parser.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace folia {
namespace {

std::string trim(const std::string& s) {
    std::size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    std::size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

std::string decodeXmlEntities(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '&') {
            if (in.compare(i, 5, "&amp;") == 0) { out.push_back('&'); i += 4; continue; }
            if (in.compare(i, 4, "&lt;") == 0) { out.push_back('<'); i += 3; continue; }
            if (in.compare(i, 4, "&gt;") == 0) { out.push_back('>'); i += 3; continue; }
            if (in.compare(i, 6, "&quot;") == 0) { out.push_back('"'); i += 5; continue; }
            if (in.compare(i, 6, "&apos;") == 0) { out.push_back('\''); i += 5; continue; }
            if (in.compare(i, 5, "&#39;") == 0) { out.push_back('\''); i += 4; continue; }
        }
        out.push_back(in[i]);
    }
    return out;
}

// Parses mm:ss.xx, mm:ss.xxx, hh:mm:ss.xxx, or raw seconds "12.34s"
bool parseTimeString(const std::string& raw, double& outSec) {
    std::string s = trim(raw);
    if (s.empty()) return false;
    if (s.back() == 's' && s.find(':') == std::string::npos) {
        char* endPtr = nullptr;
        double v = std::strtod(s.c_str(), &endPtr);
        if (endPtr && endPtr > s.c_str()) {
            outSec = v;
            return true;
        }
        return false;
    }
    std::vector<std::string> parts;
    std::size_t pos = 0;
    while (pos <= s.size()) {
        std::size_t colon = s.find(':', pos);
        if (colon == std::string::npos) {
            parts.push_back(s.substr(pos));
            break;
        }
        parts.push_back(s.substr(pos, colon - pos));
        pos = colon + 1;
    }
    if (parts.size() < 2 || parts.size() > 3) return false;
    char* endPtr = nullptr;
    if (parts.size() == 2) {
        double m = std::strtod(parts[0].c_str(), &endPtr);
        if (!endPtr || *endPtr != '\0') return false;
        double sec = std::strtod(parts[1].c_str(), &endPtr);
        if (!endPtr || *endPtr != '\0') return false;
        outSec = m * 60.0 + sec;
        return true;
    }
    double h = std::strtod(parts[0].c_str(), &endPtr);
    if (!endPtr || *endPtr != '\0') return false;
    double m = std::strtod(parts[1].c_str(), &endPtr);
    if (!endPtr || *endPtr != '\0') return false;
    double sec = std::strtod(parts[2].c_str(), &endPtr);
    if (!endPtr || *endPtr != '\0') return false;
    outSec = h * 3600.0 + m * 60.0 + sec;
    return true;
}

void finalizeLineEndTimes(LyricDocument& doc) {
    std::stable_sort(doc.lines.begin(), doc.lines.end(), [](const LyricLine& a, const LyricLine& b) {
        if (std::abs(a.startSec - b.startSec) > 1e-4) return a.startSec < b.startSec;
        return static_cast<int>(a.isBackground) < static_cast<int>(b.isBackground);
    });

    for (std::size_t i = 0; i < doc.lines.size(); ++i) {
        auto& line = doc.lines[i];
        if (line.endSec <= line.startSec) {
            if (!line.words.empty() && line.words.back().endSec > line.startSec) {
                line.endSec = line.words.back().endSec;
            } else if (i + 1 < doc.lines.size() && doc.lines[i + 1].startSec > line.startSec) {
                line.endSec = doc.lines[i + 1].startSec;
            } else {
                line.endSec = line.startSec + 4.0;
            }
        }
        if (!line.words.empty()) {
            line.hasWordTiming = true;
            doc.hasWordTiming = true;
            for (std::size_t w = 0; w < line.words.size(); ++w) {
                if (line.words[w].endSec <= line.words[w].startSec) {
                    line.words[w].endSec = (w + 1 < line.words.size())
                        ? std::max(line.words[w].startSec + 0.05, line.words[w + 1].startSec)
                        : std::max(line.words[w].startSec + 0.08, line.endSec);
                }
            }
        }
        if (!line.translation.empty()) doc.hasTranslation = true;
        if (!line.romanization.empty()) doc.hasRomanization = true;
    }

    if (doc.lines.size() == 1) {
        const std::string& t = doc.lines[0].text;
        if (t.find("纯音乐") != std::string::npos || t.find("Instrumental") != std::string::npos) {
            doc.isInstrumental = true;
        }
    }
}

std::string getXmlAttr(const std::string& tag, const std::string& attrName) {
    std::string needle = attrName + "=";
    std::size_t pos = tag.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    if (pos >= tag.size()) return {};
    char quote = tag[pos];
    if (quote != '"' && quote != '\'') return {};
    std::size_t end = tag.find(quote, pos + 1);
    if (end == std::string::npos) return {};
    return decodeXmlEntities(tag.substr(pos + 1, end - pos - 1));
}

bool parseEnhancedLrcWords(const std::string& body, double lineStart, std::vector<LyricWord>& outWords, std::string& plainText) {
    std::size_t pos = 0;
    bool found = false;
    while (pos < body.size()) {
        std::size_t lt = body.find('<', pos);
        if (lt == std::string::npos) break;
        std::size_t gt = body.find('>', lt + 1);
        if (gt == std::string::npos) break;
        double ts = 0.0;
        if (parseTimeString(body.substr(lt + 1, gt - lt - 1), ts)) {
            found = true;
            std::size_t nextLt = body.find('<', gt + 1);
            std::string seg = (nextLt == std::string::npos) ? body.substr(gt + 1) : body.substr(gt + 1, nextLt - gt - 1);
            if (!outWords.empty() && outWords.back().endSec <= outWords.back().startSec) {
                outWords.back().endSec = std::max(ts, outWords.back().startSec + 0.02);
            }
            if (!seg.empty()) {
                LyricWord w;
                w.text = seg;
                w.startSec = ts;
                w.endSec = ts;
                w.endsWithSpace = (!seg.empty() && seg.back() == ' ');
                outWords.push_back(std::move(w));
                plainText += seg;
            }
            pos = (nextLt == std::string::npos) ? body.size() : nextLt;
        } else {
            pos = gt + 1;
        }
    }
    if (found && !outWords.empty() && outWords.front().startSec < lineStart) {
        outWords.front().startSec = lineStart;
    }
    return found && !outWords.empty();
}

} // namespace

LyricDocument LyricParser::parseLrc(const std::string& text, const std::string& sourceLabel) {
    LyricDocument doc;
    doc.sourceLabel = sourceLabel;
    std::istringstream iss(text);
    std::string rawLine;

    while (std::getline(iss, rawLine)) {
        std::string line = trim(rawLine);
        if (line.empty()) continue;

        // Parse [offset:xxx]
        if (line.rfind("[offset:", 0) == 0) {
            std::size_t rb = line.find(']');
            if (rb != std::string::npos) {
                doc.defaultOffsetMs = std::atoi(line.substr(8, rb - 8).c_str());
            }
            continue;
        }

        std::vector<double> timestamps;
        std::size_t pos = 0;
        while (pos < line.size() && line[pos] == '[') {
            std::size_t rb = line.find(']', pos + 1);
            if (rb == std::string::npos) break;
            double ts = 0.0;
            if (parseTimeString(line.substr(pos + 1, rb - pos - 1), ts)) {
                timestamps.push_back(ts);
                pos = rb + 1;
            } else {
                break;
            }
        }
        if (timestamps.empty()) continue;

        std::string content = trim(line.substr(pos));
        if (content.empty()) continue;

        for (double ts : timestamps) {
            LyricLine entry;
            entry.startSec = ts;
            std::vector<LyricWord> words;
            std::string plain;
            if (parseEnhancedLrcWords(content, ts, words, plain)) {
                entry.text = plain;
                entry.words = std::move(words);
                entry.hasWordTiming = true;
            } else {
                entry.text = content;
            }
            doc.lines.push_back(std::move(entry));
        }
    }

    finalizeLineEndTimes(doc);
    return doc;
}

LyricDocument LyricParser::parseYrc(const std::string& text, const std::string& sourceLabel) {
    LyricDocument doc;
    doc.sourceLabel = sourceLabel;
    std::istringstream iss(text);
    std::string rawLine;

    while (std::getline(iss, rawLine)) {
        std::string line = trim(rawLine);
        if (line.empty() || line[0] == '{') continue; // Skip JSON credit lines
        if (line[0] != '[') continue;

        std::size_t comma = line.find(',');
        std::size_t rb = line.find(']');
        if (comma == std::string::npos || rb == std::string::npos || comma > rb) continue;

        long long lineStartMs = std::strtoll(line.substr(1, comma - 1).c_str(), nullptr, 10);
        long long lineDurMs = std::strtoll(line.substr(comma + 1, rb - comma - 1).c_str(), nullptr, 10);

        LyricLine entry;
        entry.startSec = static_cast<double>(lineStartMs) / 1000.0;
        entry.endSec = static_cast<double>(lineStartMs + std::max(0LL, lineDurMs)) / 1000.0;

        std::size_t pos = rb + 1;
        while (pos < line.size()) {
            std::size_t lp = line.find('(', pos);
            if (lp == std::string::npos) break;
            std::size_t rp = line.find(')', lp + 1);
            if (rp == std::string::npos) break;

            std::string tuple = line.substr(lp + 1, rp - lp - 1);
            std::size_t c1 = tuple.find(',');
            std::size_t c2 = (c1 == std::string::npos) ? std::string::npos : tuple.find(',', c1 + 1);
            if (c1 == std::string::npos) {
                pos = rp + 1;
                continue;
            }

            long long wStartMs = std::strtoll(tuple.substr(0, c1).c_str(), nullptr, 10);
            long long wDurMs = std::strtoll(
                tuple.substr(c1 + 1, (c2 == std::string::npos ? tuple.size() : c2) - c1 - 1).c_str(),
                nullptr, 10);

            std::size_t nextLp = line.find('(', rp + 1);
            std::string wordText = (nextLp == std::string::npos)
                ? line.substr(rp + 1)
                : line.substr(rp + 1, nextLp - rp - 1);

            if (!wordText.empty()) {
                LyricWord w;
                w.text = wordText;
                w.startSec = static_cast<double>(wStartMs) / 1000.0;
                w.endSec = static_cast<double>(wStartMs + std::max(10LL, wDurMs)) / 1000.0;
                w.endsWithSpace = (wordText.back() == ' ');
                entry.text += wordText;
                entry.words.push_back(std::move(w));
            }
            pos = (nextLp == std::string::npos) ? line.size() : nextLp;
        }

        if (!trim(entry.text).empty()) {
            entry.hasWordTiming = !entry.words.empty();
            doc.lines.push_back(std::move(entry));
        }
    }

    finalizeLineEndTimes(doc);
    return doc;
}

LyricDocument LyricParser::parseQrc(const std::string& text, const std::string& sourceLabel) {
    LyricDocument doc;
    doc.sourceLabel = sourceLabel;
    std::istringstream iss(text);
    std::string rawLine;

    while (std::getline(iss, rawLine)) {
        std::string line = trim(rawLine);
        if (line.empty() || line[0] != '[') continue;
        std::size_t comma = line.find(',');
        std::size_t rb = line.find(']');
        if (comma == std::string::npos || rb == std::string::npos || comma > rb) continue;
        if (!std::isdigit(static_cast<unsigned char>(line[1]))) continue;

        long long lineStartMs = std::strtoll(line.substr(1, comma - 1).c_str(), nullptr, 10);
        long long lineDurMs = std::strtoll(line.substr(comma + 1, rb - comma - 1).c_str(), nullptr, 10);

        LyricLine entry;
        entry.startSec = static_cast<double>(lineStartMs) / 1000.0;
        entry.endSec = static_cast<double>(lineStartMs + std::max(0LL, lineDurMs)) / 1000.0;

        // Format: word(startMs,durMs)
        std::size_t pos = rb + 1;
        while (pos < line.size()) {
            std::size_t lp = line.find('(', pos);
            if (lp == std::string::npos) break;
            std::size_t rp = line.find(')', lp + 1);
            if (rp == std::string::npos) break;

            std::string wordText = line.substr(pos, lp - pos);
            std::string tuple = line.substr(lp + 1, rp - lp - 1);
            std::size_t tc = tuple.find(',');
            if (tc != std::string::npos && !wordText.empty()) {
                long long wStartMs = std::strtoll(tuple.substr(0, tc).c_str(), nullptr, 10);
                long long wDurMs = std::strtoll(tuple.substr(tc + 1).c_str(), nullptr, 10);
                LyricWord w;
                w.text = wordText;
                w.startSec = static_cast<double>(wStartMs) / 1000.0;
                w.endSec = static_cast<double>(wStartMs + std::max(10LL, wDurMs)) / 1000.0;
                w.endsWithSpace = (wordText.back() == ' ');
                entry.text += wordText;
                entry.words.push_back(std::move(w));
            }
            pos = rp + 1;
        }

        if (!trim(entry.text).empty()) {
            entry.hasWordTiming = !entry.words.empty();
            doc.lines.push_back(std::move(entry));
        }
    }

    finalizeLineEndTimes(doc);
    return doc;
}

LyricDocument LyricParser::parseTtml(const std::string& xml, const std::string& sourceLabel) {
    LyricDocument doc;
    doc.sourceLabel = sourceLabel;

    std::size_t pos = 0;
    while (pos < xml.size()) {
        std::size_t pStart = xml.find("<p", pos);
        if (pStart == std::string::npos) break;
        if (pStart + 2 < xml.size() && !std::isspace(static_cast<unsigned char>(xml[pStart + 2])) && xml[pStart + 2] != '>') {
            pos = pStart + 2;
            continue;
        }
        std::size_t pTagEnd = xml.find('>', pStart);
        if (pTagEnd == std::string::npos) break;
        std::size_t pClose = xml.find("</p>", pTagEnd);
        if (pClose == std::string::npos) break;

        std::string pTag = xml.substr(pStart, pTagEnd - pStart + 1);
        std::string pBody = xml.substr(pTagEnd + 1, pClose - pTagEnd - 1);

        LyricLine line;
        parseTimeString(getXmlAttr(pTag, "begin"), line.startSec);
        parseTimeString(getXmlAttr(pTag, "end"), line.endSec);
        line.agentId = getXmlAttr(pTag, "ttm:agent");
        line.isDuetRight = (line.agentId == "v2" || line.agentId == "v1000");

        // Walk direct child <span> tags
        std::size_t sPos = 0;
        bool sawTimedSpan = false;
        while (sPos < pBody.size()) {
            std::size_t spOpen = pBody.find("<span", sPos);
            if (spOpen == std::string::npos) break;
            std::size_t spTagEnd = pBody.find('>', spOpen);
            if (spTagEnd == std::string::npos) break;
            std::size_t spClose = pBody.find("</span>", spTagEnd);
            if (spClose == std::string::npos) break;

            std::string spTag = pBody.substr(spOpen, spTagEnd - spOpen + 1);
            std::string spContent = decodeXmlEntities(pBody.substr(spTagEnd + 1, spClose - spTagEnd - 1));
            std::string role = getXmlAttr(spTag, "ttm:role");

            if (role == "x-translation") {
                line.translation = trim(spContent);
            } else if (role == "x-roman") {
                line.romanization = trim(spContent);
            } else if (role == "x-bg") {
                // Keep background text stripped of nested tags as secondary vocal if needed
                line.isBackground = false;
            } else {
                double wb = 0.0, we = 0.0;
                bool hasB = parseTimeString(getXmlAttr(spTag, "begin"), wb);
                bool hasE = parseTimeString(getXmlAttr(spTag, "end"), we);
                if (hasB && !spContent.empty()) {
                    sawTimedSpan = true;
                    LyricWord w;
                    w.text = spContent;
                    w.startSec = wb;
                    w.endSec = hasE ? we : wb + 0.2;
                    w.endsWithSpace = (spContent.back() == ' ');
                    line.text += spContent;
                    line.words.push_back(std::move(w));
                }
            }
            sPos = spClose + 7;
        }

        if (!sawTimedSpan) {
            // Strip tags for plain paragraph lines
            std::string stripped;
            bool inTag = false;
            for (char ch : pBody) {
                if (ch == '<') inTag = true;
                else if (ch == '>') inTag = false;
                else if (!inTag) stripped.push_back(ch);
            }
            line.text = trim(decodeXmlEntities(stripped));
        }

        if (!trim(line.text).empty()) {
            line.hasWordTiming = !line.words.empty();
            doc.lines.push_back(std::move(line));
        }
        pos = pClose + 4;
    }

    finalizeLineEndTimes(doc);
    return doc;
}

void LyricParser::mergeAuxiliaryTrack(LyricDocument& doc, const std::string& auxLrc, bool isRomanization) {
    if (auxLrc.empty() || doc.lines.empty()) return;
    LyricDocument aux = parseLrc(auxLrc);
    if (aux.lines.empty()) return;

    for (const auto& al : aux.lines) {
        int bestIdx = -1;
        double bestDiff = 0.45; // 450 ms tolerance for cross-track sync
        for (std::size_t i = 0; i < doc.lines.size(); ++i) {
            double diff = std::abs(doc.lines[i].startSec - al.startSec);
            if (diff < bestDiff) {
                bestDiff = diff;
                bestIdx = static_cast<int>(i);
            }
        }
        if (bestIdx >= 0) {
            if (isRomanization) {
                if (doc.lines[bestIdx].romanization.empty()) {
                    doc.lines[bestIdx].romanization = al.text;
                    doc.hasRomanization = true;
                }
            } else {
                if (doc.lines[bestIdx].translation.empty()) {
                    doc.lines[bestIdx].translation = al.text;
                    doc.hasTranslation = true;
                }
            }
        }
    }
}

LyricDocument LyricParser::parseAuto(
    const std::string& mainText,
    const std::string& translationLrc,
    const std::string& romanizationLrc,
    const std::string& sourceLabel) {
    LyricDocument doc;
    if (mainText.find("<tt") != std::string::npos && mainText.find("</p>") != std::string::npos) {
        doc = parseTtml(mainText, sourceLabel.empty() ? "AMLL TTML" : sourceLabel);
    } else if (mainText.find("](") != std::string::npos) {
        doc = parseYrc(mainText, sourceLabel.empty() ? "YRC 逐字" : sourceLabel);
    } else if (mainText.find("[") != std::string::npos && mainText.find(",") != std::string::npos && mainText.find("(") != std::string::npos) {
        doc = parseQrc(mainText, sourceLabel.empty() ? "QRC 逐字" : sourceLabel);
        if (doc.lines.empty()) {
            doc = parseLrc(mainText, sourceLabel.empty() ? "LRC" : sourceLabel);
        }
    } else {
        doc = parseLrc(mainText, sourceLabel.empty() ? "LRC" : sourceLabel);
    }

    if (!translationLrc.empty()) mergeAuxiliaryTrack(doc, translationLrc, false);
    if (!romanizationLrc.empty()) mergeAuxiliaryTrack(doc, romanizationLrc, true);
    return doc;
}

LyricQueryState LyricParser::queryAt(const LyricDocument& doc, double currentSec, int offsetMs) {
    LyricQueryState state;
    if (doc.lines.empty()) return state;

    const double t = currentSec + static_cast<double>(offsetMs + doc.defaultOffsetMs) / 1000.0;

    if (t < doc.lines.front().startSec) {
        state.activeIndex = -1;
        if (doc.lines.front().startSec >= 3.0) {
            state.inInstrumentalGap = true;
            state.gapProgress = static_cast<float>(std::clamp(t / doc.lines.front().startSec, 0.0, 1.0));
        }
        return state;
    }

    int idx = -1;
    for (int i = 0; i < static_cast<int>(doc.lines.size()); ++i) {
        if (t >= doc.lines[i].startSec) {
            idx = i;
        } else {
            break;
        }
    }
    state.activeIndex = idx;
    if (idx < 0) return state;

    const auto& line = doc.lines[idx];
    const double lineDur = std::max(0.05, line.endSec - line.startSec);
    state.activeLineProgress = static_cast<float>(std::clamp((t - line.startSec) / lineDur, 0.0, 1.0));

    // Check instrumental interlude between current line end and next line start
    if (t > line.endSec && idx + 1 < static_cast<int>(doc.lines.size())) {
        const double gap = doc.lines[idx + 1].startSec - line.endSec;
        if (gap >= 5.0) {
            state.inInstrumentalGap = true;
            state.gapProgress = static_cast<float>(std::clamp((t - line.endSec) / gap, 0.0, 1.0));
        }
    }

    if (line.hasWordTiming && !line.words.empty()) {
        int wIdx = -1;
        for (int w = 0; w < static_cast<int>(line.words.size()); ++w) {
            if (t >= line.words[w].startSec) {
                wIdx = w;
            } else {
                break;
            }
        }
        state.activeWordIndex = wIdx;
        if (wIdx >= 0) {
            const auto& word = line.words[wIdx];
            const double wDur = std::max(0.02, word.endSec - word.startSec);
            state.activeWordProgress = static_cast<float>(std::clamp((t - word.startSec) / wDur, 0.0, 1.0));
        }
    }

    return state;
}

} // namespace folia
