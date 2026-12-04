#pragma once

#include "folia/types.hpp"

#include <string>

namespace folia {

class LyricParser {
public:
    // Auto-detects format (TTML, YRC, QRC, Enhanced LRC, Standard LRC)
    static LyricDocument parseAuto(
        const std::string& mainText,
        const std::string& translationLrc = "",
        const std::string& romanizationLrc = "",
        const std::string& sourceLabel = "");

    static LyricDocument parseLrc(const std::string& text, const std::string& sourceLabel = "LRC");
    static LyricDocument parseYrc(const std::string& text, const std::string& sourceLabel = "YRC");
    static LyricDocument parseQrc(const std::string& text, const std::string& sourceLabel = "QRC");
    static LyricDocument parseTtml(const std::string& xml, const std::string& sourceLabel = "AMLL TTML");

    // Merges auxiliary translation / romanization LRC tracks onto an existing parsed document
    static void mergeAuxiliaryTrack(LyricDocument& doc, const std::string& auxLrc, bool isRomanization);

    // Evaluates active line, active word, and interpolation progress at playback timestamp
    static LyricQueryState queryAt(const LyricDocument& doc, double currentSec, int offsetMs = 0);
};

} // namespace folia
