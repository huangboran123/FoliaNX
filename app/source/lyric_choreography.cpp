#include "folia/app/lyric_choreography.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace folia::app {
namespace {

constexpr float kPi = 3.14159265358979323846f;

std::uint32_t decodeUtf8(const std::string& s, std::size_t& i) {
    const unsigned char c0 = static_cast<unsigned char>(s[i]);
    if (c0 < 0x80) {
        ++i;
        return c0;
    }
    if ((c0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
        std::uint32_t cp = ((c0 & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
        i += 2;
        return cp;
    }
    if ((c0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
        std::uint32_t cp = ((c0 & 0x0Fu) << 12) |
                           ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                           (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
        i += 3;
        return cp;
    }
    if ((c0 & 0xF8) == 0xF0 && i + 3 < s.size()) {
        std::uint32_t cp = ((c0 & 0x07u) << 18) |
                           ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                           ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                           (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
        i += 4;
        return cp;
    }
    ++i;
    return c0;
}

bool isCjkCodepoint(std::uint32_t cp) {
    return (cp >= 0x4E00 && cp <= 0x9FFF) ||
           (cp >= 0x3040 && cp <= 0x30FF) ||
           (cp >= 0x3400 && cp <= 0x4DBF) ||
           (cp >= 0xAC00 && cp <= 0xD7AF);
}

bool isTrailingPunct(std::uint32_t cp) {
    switch (cp) {
        case ',': case '.': case '!': case '?': case ';': case ':':
        case ')': case ']': case '}': case '"': case '\'':
        case 0xFF0C: // ，
        case 0x3002: // 。
        case 0x3001: // 、
        case 0xFF01: // ！
        case 0xFF1F: // ？
        case 0xFF1A: // ：
        case 0xFF1B: // ；
        case 0x300D: // 」
        case 0x300F: // 』
        case 0x3011: // 】
        case 0xFF09: // ）
        case 0x2026: // …
        case 0x2014: // —
        case 0x300B: // 》
        case 0x201D: // ”
            return true;
        default:
            return false;
    }
}

bool isLeadingPunct(std::uint32_t cp) {
    switch (cp) {
        case '(': case '[': case '{':
        case 0x300C: // 「
        case 0x300E: // 『
        case 0x3010: // 【
        case 0xFF08: // （
        case 0x300A: // 《
        case 0x201C: // “
            return true;
        default:
            return false;
    }
}

bool isWhitespaceCp(std::uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == 0x3000;
}

bool containsCjk(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        if (isCjkCodepoint(decodeUtf8(s, i))) return true;
    }
    return false;
}

std::string normalizeForChorusCompare(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t start = i;
        const std::uint32_t cp = decodeUtf8(s, i);
        if (isWhitespaceCp(cp) || isTrailingPunct(cp) || isLeadingPunct(cp)) continue;
        if (cp >= 'A' && cp <= 'Z') {
            out.push_back(static_cast<char>(cp - 'A' + 'a'));
        } else {
            out.append(s, start, i - start);
        }
    }
    return out;
}

void stepSpring(float& x, float& v, float target, float stiffness, float damping, float dt) {
    // Sub-stepped semi-implicit Euler keeps high-stiffness springs rock-solid even at low FPS
    const int subSteps = (dt > 0.020f) ? 3 : 2;
    const float h = dt / static_cast<float>(subSteps);
    for (int s = 0; s < subSteps; ++s) {
        const float a = stiffness * (target - x) - damping * v;
        v += a * h;
        x += v * h;
    }
}

} // namespace

std::uint32_t hashSongSeed(const std::string& key) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : key) {
        h ^= c;
        h *= 16777619u;
    }
    return h ? h : 0x9E3779B9u;
}

std::uint32_t hashMix32(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float hashUnitFloat(std::uint32_t seed, int salt) {
    const std::uint32_t h = hashMix32(seed ^ (static_cast<std::uint32_t>(salt) * 0x9E3779B9u));
    return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

std::vector<std::string> splitUtf8Codepoints(const std::string& text) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < text.size()) {
        const std::size_t start = i;
        decodeUtf8(text, i);
        out.emplace_back(text.substr(start, i - start));
    }
    return out;
}

float getClassicGlowEnvelope(float t) {
    const float u = std::clamp(t, 0.0f, 1.0f);
    if (u <= 0.30f) {
        // 30% easeOutCubic luminous ignition
        const float p = u / 0.30f;
        const float inv = 1.0f - p;
        return 1.0f - inv * inv * inv;
    }
    // 70% easeInOutQuad warm poetic decay
    const float p = (u - 0.30f) / 0.70f;
    const float ease = (p < 0.5f)
        ? (2.0f * p * p)
        : (1.0f - 2.0f * (1.0f - p) * (1.0f - p));
    return std::clamp(1.0f - ease, 0.0f, 1.0f);
}

float getCadenzaEnvelope(float t, float timeSec) {
    const float base = getClassicGlowEnvelope(t);
    // Upstream 10Hz micro-pulse during active luminosity
    const float pulse = 0.90f + 0.10f * std::sin(timeSec * 2.0f * kPi * 10.0f);
    return std::clamp(base * pulse, 0.0f, 1.0f);
}

float getCharPulseIntensity(float charProgress, float timeSec) {
    const float u = std::clamp(charProgress, 0.0f, 1.0f);
    const float attack = 1.0f - std::pow(1.0f - std::min(1.0f, u * 3.2f), 3.0f);
    const float sustain = 0.72f + 0.28f * std::sin(timeSec * 8.5f + u * 5.0f);
    return std::clamp(attack * sustain, 0.0f, 1.0f);
}

std::vector<SemanticUnit> buildCjkSemanticUnits(const LyricLine& line, std::size_t maxUnits) {
    std::vector<SemanticUnit> units;
    const double lineStart = line.startSec;
    const double lineEnd = std::max(line.endSec, line.startSec + 0.6);
    const double lineDur = lineEnd - lineStart;

    if (line.hasWordTiming && !line.words.empty()) {
        // Merge single-glyph CJK words into natural 2..3 glyph semantic chunks while preserving exact timing
        SemanticUnit cur;
        int curCjkChars = 0;
        auto flushCur = [&]() {
            if (!cur.text.empty()) {
                units.push_back(cur);
                cur = SemanticUnit{};
                curCjkChars = 0;
            }
        };

        for (std::size_t i = 0; i < line.words.size(); ++i) {
            const auto& w = line.words[i];
            if (w.text.empty()) continue;

            std::size_t idx = 0;
            const std::uint32_t firstCp = decodeUtf8(w.text, idx);
            const bool wordIsCjk = isCjkCodepoint(firstCp);
            const bool trailingP = isTrailingPunct(firstCp);

            if (trailingP && !cur.text.empty()) {
                cur.text += w.text;
                cur.endSec = std::max(cur.endSec, w.endSec);
                flushCur();
                continue;
            }
            if (trailingP && !units.empty()) {
                units.back().text += w.text;
                units.back().endSec = std::max(units.back().endSec, w.endSec);
                continue;
            }

            if (!wordIsCjk) {
                flushCur();
                SemanticUnit u;
                u.text = w.text;
                u.startSec = w.startSec;
                u.endSec = std::max(w.endSec, w.startSec + 0.12);
                u.isCjk = false;
                units.push_back(std::move(u));
            } else {
                const int cps = static_cast<int>(splitUtf8Codepoints(w.text).size());
                const bool gapBreak = !cur.text.empty() && (w.startSec - cur.endSec > 0.24);
                if (!cur.text.empty() && (curCjkChars + cps > 3 || gapBreak)) {
                    flushCur();
                }
                if (cur.text.empty()) {
                    cur.startSec = w.startSec;
                    cur.isCjk = true;
                }
                cur.text += w.text;
                cur.endSec = std::max(cur.endSec, std::max(w.endSec, w.startSec + 0.12));
                curCjkChars += cps;
                if (w.endsWithSpace || curCjkChars >= 3) {
                    flushCur();
                }
            }
        }
        flushCur();
    } else {
        // Text-only segmentation: keep Latin words whole, group CJK into balanced 2..4 char semantic units
        struct Token {
            std::string text;
            bool isCjk = false;
            bool stickyTrailing = false;
            bool stickyLeading = false;
            bool spaceBreak = false;
        };
        std::vector<Token> tokens;
        std::size_t i = 0;
        while (i < line.text.size()) {
            const std::size_t start = i;
            const std::uint32_t cp = decodeUtf8(line.text, i);
            if (isWhitespaceCp(cp)) {
                if (!tokens.empty()) tokens.back().spaceBreak = true;
                continue;
            }
            if (isCjkCodepoint(cp)) {
                tokens.push_back({line.text.substr(start, i - start), true, false, false, false});
            } else if (isTrailingPunct(cp)) {
                tokens.push_back({line.text.substr(start, i - start), false, true, false, false});
            } else if (isLeadingPunct(cp)) {
                tokens.push_back({line.text.substr(start, i - start), false, false, true, false});
            } else {
                std::size_t end = i;
                while (end < line.text.size()) {
                    std::size_t peek = end;
                    const std::uint32_t nextCp = decodeUtf8(line.text, peek);
                    if (isWhitespaceCp(nextCp) || isCjkCodepoint(nextCp) ||
                        isTrailingPunct(nextCp) || isLeadingPunct(nextCp)) {
                        break;
                    }
                    end = peek;
                }
                i = end;
                tokens.push_back({line.text.substr(start, end - start), false, false, false, false});
            }
        }

        // Count CJK density to choose crisp 2..3 char rhythm chunks
        int cjkTotal = 0;
        for (const auto& t : tokens) {
            if (t.isCjk) ++cjkTotal;
        }
        const int targetChunk = (cjkTotal >= 12) ? 3 : ((cjkTotal >= 5) ? 2 : 3);

        std::string curText;
        int curCount = 0;
        bool curCjk = false;
        auto pushUnit = [&]() {
            if (!curText.empty()) {
                SemanticUnit u;
                u.text = curText;
                u.isCjk = curCjk;
                units.push_back(std::move(u));
                curText.clear();
                curCount = 0;
                curCjk = false;
            }
        };

        for (std::size_t t = 0; t < tokens.size(); ++t) {
            const auto& tok = tokens[t];
            if (tok.stickyTrailing) {
                if (!curText.empty()) {
                    curText += tok.text;
                    pushUnit();
                } else if (!units.empty()) {
                    units.back().text += tok.text;
                }
                continue;
            }
            if (tok.stickyLeading) {
                pushUnit();
                curText = tok.text;
                continue;
            }
            if (tok.isCjk) {
                if (!curText.empty() && !curCjk && curCount > 0) pushUnit();
                curText += tok.text;
                curCjk = true;
                ++curCount;
                if (tok.spaceBreak || curCount >= targetChunk) {
                    pushUnit();
                }
            } else {
                if (curCjk && curCount > 0) pushUnit();
                if (!curText.empty() && curCount > 0) curText += " ";
                curText += tok.text;
                ++curCount;
                if (curCount >= 2 || tok.text.size() >= 6) {
                    pushUnit();
                }
            }
        }
        pushUnit();

        // Assign proportional timing spans across the line duration
        std::size_t totalWeight = 0;
        std::vector<std::size_t> weights;
        weights.reserve(units.size());
        for (const auto& u : units) {
            const std::size_t w = std::max<std::size_t>(1, splitUtf8Codepoints(u.text).size());
            weights.push_back(w);
            totalWeight += w;
        }
        double cursor = lineStart;
        for (std::size_t uIdx = 0; uIdx < units.size(); ++uIdx) {
            const double frac = totalWeight > 0
                ? static_cast<double>(weights[uIdx]) / static_cast<double>(totalWeight)
                : (1.0 / static_cast<double>(std::max<std::size_t>(1, units.size())));
            const double dur = std::max(0.14, lineDur * frac);
            units[uIdx].startSec = cursor;
            units[uIdx].endSec = std::min(lineEnd, cursor + dur);
            cursor = units[uIdx].endSec;
        }
        if (!units.empty()) {
            units.back().endSec = lineEnd;
        }
    }

    // Coalesce if too many units for clean visual layout
    while (units.size() > maxUnits && units.size() >= 2) {
        std::size_t bestIdx = 0;
        std::size_t bestLen = 10000;
        for (std::size_t i = 0; i + 1 < units.size(); ++i) {
            const std::size_t len = units[i].text.size() + units[i + 1].text.size();
            if (len < bestLen) {
                bestLen = len;
                bestIdx = i;
            }
        }
        if (!units[bestIdx].isCjk && !units[bestIdx + 1].isCjk) {
            units[bestIdx].text += " ";
        }
        units[bestIdx].text += units[bestIdx + 1].text;
        units[bestIdx].endSec = std::max(units[bestIdx].endSec, units[bestIdx + 1].endSec);
        units[bestIdx].isCjk = units[bestIdx].isCjk || units[bestIdx + 1].isCjk;
        units.erase(units.begin() + static_cast<std::ptrdiff_t>(bestIdx + 1));
    }

    // Mark the most expressive unit as keyword (longest or closing focal phrase)
    if (!units.empty()) {
        std::size_t kw = units.size() - 1;
        std::size_t bestScore = 0;
        for (std::size_t i = 0; i < units.size(); ++i) {
            const std::size_t score = splitUtf8Codepoints(units[i].text).size() + (i == units.size() - 1 ? 1 : 0);
            if (score > bestScore) {
                bestScore = score;
                kw = i;
            }
        }
        units[kw].isKeyword = true;
    }

    return units;
}

std::vector<std::string> splitTiltDisplayLines(const LyricLine& line, std::uint32_t seed) {
    std::vector<std::string> out;
    if (line.text.empty()) return out;

    const auto units = buildCjkSemanticUnits(line, 8);
    if (units.size() <= 1) {
        out.push_back(line.text);
        return out;
    }

    // Probabilistic 1..4 expressive Tilt lines (favoring dramatic 2..3 line diagonal stacks)
    const float r = hashUnitFloat(seed, 71);
    int desiredLines = 2;
    if (units.size() <= 2) {
        desiredLines = (r < 0.35f) ? 1 : 2;
    } else if (units.size() <= 4) {
        desiredLines = (r < 0.16f) ? 1 : ((r < 0.68f) ? 2 : 3);
    } else {
        desiredLines = (r < 0.25f) ? 2 : ((r < 0.78f) ? 3 : 4);
    }
    desiredLines = std::clamp(desiredLines, 1, std::min(4, static_cast<int>(units.size())));

    if (desiredLines == 1) {
        out.push_back(line.text);
        return out;
    }

    // Distribute semantic units across desiredLines, deliberately allowing a punchy short last line
    const int n = static_cast<int>(units.size());
    int cursor = 0;
    for (int row = 0; row < desiredLines && cursor < n; ++row) {
        const int remRows = desiredLines - row;
        const int remUnits = n - cursor;
        int take = (row == desiredLines - 1)
            ? remUnits
            : std::max(1, (remUnits + remRows - 1) / remRows);
        if (row == desiredLines - 2 && remUnits >= 3 && hashUnitFloat(seed, 103 + row) > 0.42f) {
            take = std::min(remUnits - 1, take + 1); // creates signature short punchy final Tilt line!
        }
        std::string rowText;
        for (int k = 0; k < take && cursor < n; ++k, ++cursor) {
            if (!rowText.empty() && !units[static_cast<std::size_t>(cursor)].isCjk) {
                rowText += " ";
            }
            rowText += units[static_cast<std::size_t>(cursor)].text;
        }
        if (!rowText.empty()) out.push_back(std::move(rowText));
    }
    return out;
}

void pickPendoloKeywordRange(const LyricLine& line, std::uint32_t seed, int& outStartCp, int& outEndCp) {
    const auto cps = splitUtf8Codepoints(line.text);
    const int total = static_cast<int>(cps.size());
    if (total <= 2) {
        outStartCp = 0;
        outEndCp = total;
        return;
    }
    const auto units = buildCjkSemanticUnits(line, 8);
    int offset = 0;
    for (const auto& u : units) {
        const int len = static_cast<int>(splitUtf8Codepoints(u.text).size());
        if (u.isKeyword && len > 0) {
            outStartCp = std::clamp(offset, 0, total);
            outEndCp = std::clamp(offset + len, outStartCp, total);
            return;
        }
        offset += len;
    }
    const int span = std::clamp(total / 3, 2, 5);
    const int start = static_cast<int>(hashUnitFloat(seed, 19) * static_cast<float>(std::max(1, total - span)));
    outStartCp = start;
    outEndCp = std::min(total, start + span);
}

int SongProgram::paragraphForLine(int lineIdx) const {
    if (lineIdx < 0 || static_cast<std::size_t>(lineIdx) >= lineToParagraph.size()) return -1;
    return lineToParagraph[static_cast<std::size_t>(lineIdx)];
}

const ParagraphSpan* SongProgram::spanForLine(int lineIdx) const {
    const int p = paragraphForLine(lineIdx);
    if (p < 0 || static_cast<std::size_t>(p) >= paragraphs.size()) return nullptr;
    return &paragraphs[static_cast<std::size_t>(p)];
}

const InterludeSpan* SongProgram::activeInterlude(double curSec) const {
    for (const auto& gap : interludes) {
        if (curSec >= gap.startSec && curSec <= gap.endSec) {
            return &gap;
        }
    }
    return nullptr;
}

bool SongProgram::isOutroCardActive(double curSec) const {
    return outroCard.valid && curSec >= outroCard.startSec && curSec <= outroCard.endSec;
}

SongProgram compileSongProgram(const std::string& trackKey, const LyricDocument& doc, double durationSec) {
    SongProgram prog;
    prog.trackKey = trackKey;
    prog.lineCount = doc.lines.size();
    prog.songSeed = hashSongSeed(trackKey.empty() ? doc.sourceLabel : trackKey);
    prog.lineToParagraph.assign(doc.lines.size(), -1);
    prog.valid = true;

    if (doc.lines.empty()) {
        if (durationSec > 4.0) {
            prog.interludes.push_back({0.0, durationSec, true, false});
            prog.introCard = {true, 0.0, std::min(6.0, durationSec * 0.35)};
        }
        return prog;
    }

    // Build visual renderEndTime per line (clamped to next line start, exact paragraphStructure.ts)
    const int totalLines = static_cast<int>(doc.lines.size());
    std::vector<double> renderEnd(static_cast<std::size_t>(totalLines), 0.0);
    for (int i = 0; i < totalLines; ++i) {
        const auto& ln = doc.lines[static_cast<std::size_t>(i)];
        double endT = std::max(ln.endSec, ln.startSec + 0.6);
        if (i + 1 < totalLines) {
            endT = std::min(endT, doc.lines[static_cast<std::size_t>(i + 1)].startSec);
        }
        renderEnd[static_cast<std::size_t>(i)] = std::max(ln.startSec, endT);
    }

    // 1) Detect intro title card, mid-song interludes, and closing outro credit card
    if (doc.lines.front().startSec >= 2.2) {
        prog.introCard = {true, 0.0, doc.lines.front().startSec};
        if (doc.lines.front().startSec >= 3.0) {
            prog.interludes.push_back({0.0, doc.lines.front().startSec, true, false});
        }
    }
    for (int i = 0; i + 1 < totalLines; ++i) {
        const double endA = renderEnd[static_cast<std::size_t>(i)];
        const double startB = doc.lines[static_cast<std::size_t>(i + 1)].startSec;
        if (startB - endA >= 3.2) {
            prog.interludes.push_back({endA, startB, false, false});
        }
    }
    const double lastEnd = std::max(doc.lines.back().endSec, doc.lines.back().startSec + 2.0);
    if (durationSec > lastEnd + 2.8) {
        prog.outroCard = {true, lastEnd + 0.4, durationSec};
        if (durationSec > lastEnd + 3.5) {
            prog.interludes.push_back({lastEnd, durationSec, false, true});
        }
    }

    // 2) Upstream paragraphStructure.ts adaptive gap threshold: median(positiveGaps) * 2.5 clamped [1.25s, 3.5s]
    std::vector<double> posGaps;
    posGaps.reserve(static_cast<std::size_t>(totalLines));
    for (int i = 1; i < totalLines; ++i) {
        const double g = doc.lines[static_cast<std::size_t>(i)].startSec - renderEnd[static_cast<std::size_t>(i - 1)];
        if (g > 0.05) posGaps.push_back(g);
    }
    double medianGap = 0.5;
    if (!posGaps.empty()) {
        std::sort(posGaps.begin(), posGaps.end());
        const std::size_t mid = posGaps.size() / 2;
        medianGap = (posGaps.size() % 2 == 0)
            ? (posGaps[mid - 1] + posGaps[mid]) * 0.5
            : posGaps[mid];
    }
    const double gapThreshold = std::clamp(medianGap * 2.5, 1.25, 3.5);
    prog.gapThresholdSec = gapThreshold;

    // 3) Draft raw paragraphs at time gaps or metadata/duet shifts, then recursively split oversized (>6 lines or >18s)
    struct RawDraft {
        int startLine = 0;
        int endLine = 0; // inclusive
        ParagraphBoundary boundary = ParagraphBoundary::SongStart;
    };

    auto pushSplitOversized = [&](const RawDraft& draft, std::vector<RawDraft>& out) {
        constexpr int kMaxLines = 6;
        constexpr double kMaxDur = 18.0;
        std::vector<RawDraft> stack;
        stack.push_back(draft);
        int guard = 0;
        while (!stack.empty() && guard++ < 256) {
            RawDraft cur = stack.back();
            stack.pop_back();
            const int len = cur.endLine - cur.startLine + 1;
            const double dur = renderEnd[static_cast<std::size_t>(cur.endLine)]
                             - doc.lines[static_cast<std::size_t>(cur.startLine)].startSec;
            if (len <= kMaxLines && (len <= 1 || dur <= kMaxDur)) {
                out.push_back(cur);
                continue;
            }
            // Find largest internal gap (candidates in [start+2 .. end-1])
            int bestSplit = cur.startLine + std::min(4, len - 1);
            double bestGap = -1.0;
            for (int cand = cur.startLine + 2; cand <= cur.endLine - 1; ++cand) {
                const double g = doc.lines[static_cast<std::size_t>(cand)].startSec
                               - renderEnd[static_cast<std::size_t>(cand - 1)];
                if (g > bestGap) {
                    bestGap = g;
                    bestSplit = cand;
                }
            }
            bestSplit = std::clamp(bestSplit, cur.startLine + 1, cur.endLine);
            const ParagraphBoundary rightBound = (bestSplit - cur.startLine >= kMaxLines)
                ? ParagraphBoundary::LineCap
                : ParagraphBoundary::DurationCap;
            // Push right first so LIFO stack emits left before right in chronological order
            stack.push_back({bestSplit, cur.endLine, rightBound});
            stack.push_back({cur.startLine, bestSplit - 1, cur.boundary});
        }
    };

    std::vector<RawDraft> drafts;
    int curStart = 0;
    ParagraphBoundary curBoundary = ParagraphBoundary::SongStart;
    for (int i = 1; i < totalLines; ++i) {
        const auto& prevLn = doc.lines[static_cast<std::size_t>(i - 1)];
        const auto& nextLn = doc.lines[static_cast<std::size_t>(i)];
        const double g = nextLn.startSec - renderEnd[static_cast<std::size_t>(i - 1)];
        const bool metaShift = (prevLn.isDuetRight != nextLn.isDuetRight) ||
                               (!prevLn.agentId.empty() && !nextLn.agentId.empty() && prevLn.agentId != nextLn.agentId);
        if (metaShift || g >= gapThreshold) {
            pushSplitOversized({curStart, i - 1, curBoundary}, drafts);
            curStart = i;
            curBoundary = metaShift ? ParagraphBoundary::Metadata : ParagraphBoundary::TimeGap;
        }
    }
    pushSplitOversized({curStart, totalLines - 1, curBoundary}, drafts);

    // 4) Repeated-line histogram for chorus detection + upstream 6-class ParagraphKind & ShotDirective compilation
    std::unordered_map<std::string, int> normFreq;
    for (const auto& l : doc.lines) {
        const std::string norm = normalizeForChorusCompare(l.text);
        if (norm.size() >= 6) ++normFreq[norm];
    }

    auto countExclamations = [](const std::string& text) -> int {
        int c = 0;
        std::size_t i = 0;
        while (i < text.size()) {
            const std::uint32_t cp = decodeUtf8(text, i);
            if (cp == '!' || cp == '?' || cp == 0xFF01 || cp == 0xFF1F || cp == 0x2026) ++c;
        }
        return c;
    };

    const int totalParas = static_cast<int>(drafts.size());
    for (int pIdx = 0; pIdx < totalParas; ++pIdx) {
        const auto& d = drafts[static_cast<std::size_t>(pIdx)];
        ParagraphSpan span;
        span.startLine = d.startLine;
        span.endLine = d.endLine;
        span.boundary = d.boundary;
        span.startSec = doc.lines[static_cast<std::size_t>(d.startLine)].startSec;
        span.endSec = std::max(renderEnd[static_cast<std::size_t>(d.endLine)],
                               doc.lines[static_cast<std::size_t>(d.endLine)].startSec + 1.2);

        int repeatedLines = 0;
        int unitCount = 0;
        int punctCount = 0;
        for (int k = d.startLine; k <= d.endLine; ++k) {
            const auto& ln = doc.lines[static_cast<std::size_t>(k)];
            const std::string norm = normalizeForChorusCompare(ln.text);
            auto it = normFreq.find(norm);
            if (it != normFreq.end() && it->second >= 2) ++repeatedLines;
            unitCount += static_cast<int>(buildCjkSemanticUnits(ln, 12).size());
            punctCount += countExclamations(ln.text);
        }
        const int pCount = d.endLine - d.startLine + 1;
        const double spanDur = std::max(1.0, span.endSec - span.startSec);
        const double linesPerMin = static_cast<double>(pCount) * 60.0 / spanDur;
        const double unitsPerSec = static_cast<double>(unitCount) / spanDur;

        span.isChorus = (repeatedLines >= 2) ||
                        (repeatedLines >= 1 && pCount <= 3) ||
                        (linesPerMin >= 21.0 && pIdx > 0);

        // Exact upstream classifyParagraph priority: chorus -> break -> outro -> breath -> lift -> verse
        if (span.isChorus) {
            span.kind = ParagraphKind::Chorus;
        } else if (pIdx > 0 && pIdx + 1 < totalParas && d.boundary == ParagraphBoundary::TimeGap && pCount <= 2) {
            span.kind = ParagraphKind::Break;
        } else if (pIdx == totalParas - 1 && totalParas > 1) {
            span.kind = ParagraphKind::Outro;
        } else if (spanDur <= 3.5 || unitCount <= 3) {
            span.kind = ParagraphKind::Breath;
        } else if (punctCount >= 2 || unitsPerSec > 2.5) {
            span.kind = ParagraphKind::Lift;
        } else {
            span.kind = ParagraphKind::Verse;
        }

        // Compile per-paragraph ShotDirective (camera framing energy, zoom bias, optical transition)
        switch (span.kind) {
            case ParagraphKind::Chorus:
                span.shot = {0.95f, 1.055f, (pIdx & 1) ? 2 : 1, true};
                break;
            case ParagraphKind::Lift:
                span.shot = {0.76f, 1.030f, 1, true};
                break;
            case ParagraphKind::Break:
                span.shot = {0.42f, 0.960f, 3, false};
                break;
            case ParagraphKind::Breath:
                span.shot = {0.32f, 0.980f, 0, false};
                break;
            case ParagraphKind::Outro:
                span.shot = {0.38f, 0.950f, 0, false};
                break;
            case ParagraphKind::Verse:
            default:
                span.shot = {0.54f, 1.000f, 0, false};
                break;
        }

        // Deterministic Lumiere 10-rig assignment (never same rig twice in a row)
        static constexpr LumiereRigKind kChorusRigs[5] = {
            LumiereRigKind::Prism,
            LumiereRigKind::Stage,
            LumiereRigKind::Zenith,
            LumiereRigKind::Astral,
            LumiereRigKind::Wave,
        };
        static constexpr LumiereRigKind kVerseRigs[5] = {
            LumiereRigKind::Botany,
            LumiereRigKind::Caustic,
            LumiereRigKind::Optics,
            LumiereRigKind::Lattice,
            LumiereRigKind::Motes,
        };
        const int pick = static_cast<int>(hashUnitFloat(prog.songSeed, 311 + pIdx * 17) * 5.0f) % 5;
        LumiereRigKind rig = (span.kind == ParagraphKind::Chorus || span.kind == ParagraphKind::Lift)
            ? kChorusRigs[pick] : kVerseRigs[pick];
        if (!prog.paragraphs.empty() && prog.paragraphs.back().lumiereRig == rig) {
            rig = static_cast<LumiereRigKind>(
                (static_cast<int>(rig) + 1) % static_cast<int>(LumiereRigKind::Count));
        }
        span.lumiereRig = rig;

        for (int k = d.startLine; k <= d.endLine; ++k) {
            prog.lineToParagraph[static_cast<std::size_t>(k)] = pIdx;
        }
        prog.paragraphs.push_back(span);
    }

    // 3) Compile full-song Fume 2D editorial magazine world layout
    prog.fumeLines.reserve(doc.lines.size());
    float cursorY = 0.0f;
    float paraAnchorX = 0.0f;
    for (int pIdx = 0; pIdx < static_cast<int>(prog.paragraphs.size()); ++pIdx) {
        const auto& span = prog.paragraphs[static_cast<std::size_t>(pIdx)];
        // Editorial spread alternates horizontal columns softly between paragraphs so camera pans gracefully
        const int colPattern = (pIdx + static_cast<int>(prog.songSeed & 3u)) % 3;
        if (colPattern == 0) paraAnchorX = -125.0f;
        else if (colPattern == 1) paraAnchorX = 115.0f;
        else paraAnchorX = 0.0f;

        if (pIdx > 0) cursorY += 130.0f; // Magazine section breather

        for (int li = span.startLine; li <= span.endLine; ++li) {
            const auto& line = doc.lines[static_cast<std::size_t>(li)];
            const int localRow = li - span.startLine;
            const std::size_t cpLen = splitUtf8Codepoints(line.text).size();

            FumeLinePlacement pl;
            pl.lineIndex = li;
            pl.paragraphIndex = pIdx;
            pl.startsParagraph = (localRow == 0);
            pl.stampSeed = hashMix32(prog.songSeed ^ static_cast<std::uint32_t>(li * 7919 + 13));

            if (span.isChorus && localRow == 0) {
                pl.role = FumeLineRole::Hero;
                pl.fontScale = (cpLen <= 12) ? 1.38f : 1.18f;
                pl.useSerif = true;
            } else if (cpLen <= 8 && localRow == (span.endLine - span.startLine)) {
                pl.role = FumeLineRole::PullQuote;
                pl.fontScale = 1.24f;
                pl.useSerif = true;
            } else if (line.isBackground) {
                pl.role = FumeLineRole::Caption;
                pl.fontScale = 0.84f;
                pl.useSerif = false;
            } else {
                pl.role = FumeLineRole::Editorial;
                pl.fontScale = (cpLen > 20) ? 0.90f : (0.98f + hashUnitFloat(pl.stampSeed, 3) * 0.16f);
                pl.useSerif = (localRow % 2 == 0) || containsCjk(line.text);
            }

            if (colPattern == 0) pl.align = -1;
            else if (colPattern == 1) pl.align = 1;
            else pl.align = 0;

            const float microIndent = (hashUnitFloat(pl.stampSeed, 9) - 0.5f) * 44.0f;
            pl.worldX = paraAnchorX + microIndent;
            pl.worldY = cursorY;

            const float rowStep = (pl.role == FumeLineRole::Hero) ? 92.0f
                : ((pl.role == FumeLineRole::PullQuote) ? 84.0f : 72.0f);
            cursorY += rowStep;
            prog.fumeLines.push_back(pl);
        }
    }

    return prog;
}

std::vector<PartitaSlot> computePartitaSlots(
    const std::vector<SemanticUnit>& units,
    float stageW,
    float stageH,
    std::uint32_t seed) {
    std::vector<PartitaSlot> slots;
    const int n = static_cast<int>(units.size());
    if (n == 0) return slots;
    slots.resize(static_cast<std::size_t>(n));

    const int cols = (n <= 2) ? n : ((n <= 5) ? 2 : 3);
    const float usableW = stageW * 0.72f;
    const float usableH = stageH * 0.52f;
    const float left = stageW * 0.14f;
    const float top = stageH * 0.21f;

    struct Box { float x, y, hw, hh; };
    std::vector<Box> boxes(static_cast<std::size_t>(n));

    for (int i = 0; i < n; ++i) {
        const int col = i % cols;
        const int row = i / cols;
        const int rowsInCol = (n - 1 - col) / cols + 1;
        const auto& u = units[static_cast<std::size_t>(i)];
        const int cpLen = static_cast<int>(splitUtf8Codepoints(u.text).size());

        PartitaSlot s;
        s.columnIndex = col;
        s.fontSize = u.isKeyword ? 50.0f : (cpLen <= 3 ? 42.0f : (cpLen <= 6 ? 36.0f : 31.0f));
        s.restAngle = (hashUnitFloat(seed, 41 + i * 7) - 0.5f) * 0.085f;
        s.hasCrosshair = (i == 0 || u.isKeyword || (i == n - 1 && n >= 3));

        const float colFrac = (cols == 1) ? 0.5f : (static_cast<float>(col) + 0.5f) / static_cast<float>(cols);
        const float rowFrac = (rowsInCol <= 1) ? 0.5f : (static_cast<float>(row) + 0.5f) / static_cast<float>(rowsInCol);
        const float staggerY = (col % 2 == 1) ? 28.0f : -14.0f;
        const float jitterX = (hashUnitFloat(seed, 101 + i * 11) - 0.5f) * 66.0f;
        const float jitterY = (hashUnitFloat(seed, 211 + i * 13) - 0.5f) * 34.0f;

        s.cx = std::clamp(left + usableW * colFrac + jitterX, stageW * 0.16f, stageW * 0.84f);
        s.cy = std::clamp(top + usableH * rowFrac + staggerY + jitterY, stageH * 0.20f, stageH * 0.72f);

        const float estW = static_cast<float>(std::max(2, cpLen)) * s.fontSize * (u.isCjk ? 0.96f : 0.60f);
        boxes[static_cast<std::size_t>(i)] = {s.cx, s.cy, estW * 0.54f + 22.0f, s.fontSize * 0.65f + 14.0f};
        slots[static_cast<std::size_t>(i)] = s;
    }

    // Iterative anti-overlap repulsion (exact visual separation like upstream partita layout)
    for (int iter = 0; iter < 6; ++iter) {
        for (int i = 0; i < n; ++i) {
            for (int j = i + 1; j < n; ++j) {
                auto& a = boxes[static_cast<std::size_t>(i)];
                auto& b = boxes[static_cast<std::size_t>(j)];
                const float dx = b.x - a.x;
                const float dy = b.y - a.y;
                const float ox = (a.hw + b.hw) - std::fabs(dx);
                const float oy = (a.hh + b.hh) - std::fabs(dy);
                if (ox > 0.0f && oy > 0.0f) {
                    if (oy <= ox) {
                        const float push = oy * 0.52f * (dy >= 0.0f ? 1.0f : -1.0f);
                        a.y -= push;
                        b.y += push;
                    } else {
                        const float push = ox * 0.52f * (dx >= 0.0f ? 1.0f : -1.0f);
                        a.x -= push;
                        b.x += push;
                    }
                    a.x = std::clamp(a.x, stageW * 0.14f, stageW * 0.86f);
                    b.x = std::clamp(b.x, stageW * 0.14f, stageW * 0.86f);
                    a.y = std::clamp(a.y, stageH * 0.18f, stageH * 0.74f);
                    b.y = std::clamp(b.y, stageH * 0.18f, stageH * 0.74f);
                }
            }
        }
    }

    for (int i = 0; i < n; ++i) {
        slots[static_cast<std::size_t>(i)].cx = boxes[static_cast<std::size_t>(i)].x;
        slots[static_cast<std::size_t>(i)].cy = boxes[static_cast<std::size_t>(i)].y;
    }
    return slots;
}

std::vector<CadenzaSlot> computeCadenzaSlots(
    const std::vector<SemanticUnit>& units,
    float stageW,
    float stageH,
    std::uint32_t seed) {
    std::vector<CadenzaSlot> slots;
    const int n = static_cast<int>(units.size());
    if (n == 0) return slots;
    slots.resize(static_cast<std::size_t>(n));

    const float centerX = stageW * 0.50f;
    const float centerY = stageH * 0.46f;
    const float rx = stageW * 0.31f;
    const float ry = stageH * 0.23f;

    struct Box { float x, y, hw, hh; };
    std::vector<Box> boxes(static_cast<std::size_t>(n));

    const float baseAngle = hashUnitFloat(seed, 53) * 2.0f * kPi;
    for (int i = 0; i < n; ++i) {
        const auto& u = units[static_cast<std::size_t>(i)];
        const int cpLen = static_cast<int>(splitUtf8Codepoints(u.text).size());

        CadenzaSlot s;
        s.isHero = u.isKeyword || (n == 1);
        s.depth = s.isHero ? 0.0f : ((i % 3 == 2) ? 2.0f : ((i % 2 == 0) ? 0.5f : 1.2f));
        s.fontSize = s.isHero ? 50.0f : (s.depth > 1.5f ? 30.0f : 38.0f);

        if (s.isHero) {
            s.orbitAngle = baseAngle;
            s.cx = centerX + (hashUnitFloat(seed, 61 + i) - 0.5f) * 90.0f;
            s.cy = centerY + (hashUnitFloat(seed, 67 + i) - 0.5f) * 44.0f;
        } else {
            // Golden-angle constellation distribution around hero center
            const float angle = baseAngle + static_cast<float>(i + 1) * 2.3999632f;
            const float radScale = 0.62f + 0.36f * hashUnitFloat(seed, 83 + i * 5);
            s.orbitAngle = angle;
            s.cx = std::clamp(centerX + std::cos(angle) * rx * radScale, stageW * 0.14f, stageW * 0.86f);
            s.cy = std::clamp(centerY + std::sin(angle) * ry * radScale, stageH * 0.18f, stageH * 0.74f);
        }

        const float estW = static_cast<float>(std::max(2, cpLen)) * s.fontSize * (u.isCjk ? 0.94f : 0.58f);
        boxes[static_cast<std::size_t>(i)] = {s.cx, s.cy, estW * 0.54f + 24.0f, s.fontSize * 0.66f + 16.0f};
        slots[static_cast<std::size_t>(i)] = s;
    }

    // Collision-avoiding constellation separation
    for (int iter = 0; iter < 8; ++iter) {
        for (int i = 0; i < n; ++i) {
            for (int j = i + 1; j < n; ++j) {
                auto& a = boxes[static_cast<std::size_t>(i)];
                auto& b = boxes[static_cast<std::size_t>(j)];
                const float dx = b.x - a.x;
                const float dy = b.y - a.y;
                const float ox = (a.hw + b.hw) - std::fabs(dx);
                const float oy = (a.hh + b.hh) - std::fabs(dy);
                if (ox > 0.0f && oy > 0.0f) {
                    const float wA = slots[static_cast<std::size_t>(i)].isHero ? 0.22f : 0.50f;
                    const float wB = slots[static_cast<std::size_t>(j)].isHero ? 0.22f : 0.50f;
                    if (oy <= ox) {
                        const float dir = (dy >= 0.0f) ? 1.0f : -1.0f;
                        a.y -= oy * wA * dir;
                        b.y += oy * wB * dir;
                    } else {
                        const float dir = (dx >= 0.0f) ? 1.0f : -1.0f;
                        a.x -= ox * wA * dir;
                        b.x += ox * wB * dir;
                    }
                    a.x = std::clamp(a.x, stageW * 0.13f, stageW * 0.87f);
                    b.x = std::clamp(b.x, stageW * 0.13f, stageW * 0.87f);
                    a.y = std::clamp(a.y, stageH * 0.17f, stageH * 0.75f);
                    b.y = std::clamp(b.y, stageH * 0.17f, stageH * 0.75f);
                }
            }
        }
    }

    for (int i = 0; i < n; ++i) {
        slots[static_cast<std::size_t>(i)].cx = boxes[static_cast<std::size_t>(i)].x;
        slots[static_cast<std::size_t>(i)].cy = boxes[static_cast<std::size_t>(i)].y;
    }
    return slots;
}

void KineticWordPool::resetForLine(int lineIndex, int wordCount, std::uint32_t seed) {
    lineIndex_ = lineIndex;
    count_ = std::clamp(wordCount, 0, kMaxWords);
    seed_ = seed;
    for (int i = 0; i < count_; ++i) {
        auto& st = states_[static_cast<std::size_t>(i)];
        st = KineticWordState{};
        st.phase = KineticPhase::Waiting;
        st.scale = 0.84f;
        st.offsetX = (hashUnitFloat(seed, 503 + i * 7) - 0.5f) * 28.0f;
        st.offsetY = 20.0f + hashUnitFloat(seed, 601 + i * 11) * 14.0f;
        st.rotationDeg = (hashUnitFloat(seed, 709 + i * 13) - 0.5f) * 6.0f;
        st.glowEnvelope = 0.0f;
        st.rippleAge = -1.0f;
        st.activeElapsed = 0.0f;
    }
}

void KineticWordPool::step(
    float dtSec,
    double curSec,
    const std::vector<SemanticUnit>& units,
    bool isChorus,
    float beatImpact) {
    const float dt = std::clamp(dtSec, 0.001f, 0.050f);
    const int n = std::min(count_, static_cast<int>(units.size()));

    // Exact Framer Motion GlowWord spring parameters: stiffness=200, damping=20
    constexpr float kStiffness = 200.0f;
    constexpr float kDamping = 20.0f;

    for (int i = 0; i < n; ++i) {
        auto& st = states_[static_cast<std::size_t>(i)];
        const auto& u = units[static_cast<std::size_t>(i)];
        const double dur = std::max(0.18, u.endSec - u.startSec);

        KineticPhase nextPhase = KineticPhase::Waiting;
        float progress = 0.0f;
        if (curSec >= u.endSec) {
            nextPhase = KineticPhase::Passed;
            progress = 1.0f;
        } else if (curSec >= u.startSec) {
            nextPhase = KineticPhase::Active;
            progress = static_cast<float>(std::clamp((curSec - u.startSec) / dur, 0.0, 1.0));
        }

        if (nextPhase == KineticPhase::Active && st.phase == KineticPhase::Waiting) {
            // Trigger chorus/accent expanding halo ripple ring on word ignition
            if (isChorus || u.isKeyword) {
                st.rippleAge = 0.0f;
            }
            st.scaleVel += isChorus ? 3.2f : 1.9f;
        }
        st.phase = nextPhase;

        float targetScale = 0.86f;
        float targetOffX = 0.0f;
        float targetOffY = 18.0f;
        if (st.phase == KineticPhase::Active) {
            st.activeElapsed += dt;
            // Upstream GlowWord active pop up to 1.4x (modulated by beat)
            targetScale = (u.isKeyword ? 1.38f : 1.24f) + beatImpact * 0.09f;
            targetOffX = 0.0f;
            targetOffY = -6.0f;
            st.glowEnvelope = getClassicGlowEnvelope(progress);
        } else if (st.phase == KineticPhase::Passed) {
            st.activeElapsed += dt;
            targetScale = 1.03f;
            targetOffX = 0.0f;
            targetOffY = 0.0f;
            // Gentle 5-second slow post-ignition drift rotation
            const float driftDir = (i % 2 == 0) ? 1.0f : -1.0f;
            st.rotationDeg = std::clamp(st.rotationDeg + driftDir * dt * 0.42f, -5.5f, 5.5f);
            st.glowEnvelope = std::max(0.0f, st.glowEnvelope - dt * 1.4f);
        } else {
            targetScale = 0.86f;
            targetOffX = (hashUnitFloat(seed_, 503 + i * 7) - 0.5f) * 20.0f;
            targetOffY = 16.0f;
            st.glowEnvelope = 0.0f;
        }

        stepSpring(st.scale, st.scaleVel, targetScale, kStiffness, kDamping, dt);
        stepSpring(st.offsetX, st.offsetXVel, targetOffX, kStiffness * 0.7f, kDamping * 0.9f, dt);
        stepSpring(st.offsetY, st.offsetYVel, targetOffY, kStiffness * 0.8f, kDamping * 0.95f, dt);

        if (st.rippleAge >= 0.0f) {
            st.rippleAge += dt;
            if (st.rippleAge > 1.35f) st.rippleAge = -1.0f;
        }
    }
}

} // namespace folia::app
