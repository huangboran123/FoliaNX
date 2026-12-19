#include "folia/audio_probe.hpp"

namespace folia {
namespace {

bool containsAscii(const std::uint8_t* p, std::size_t len, const char* tag, std::size_t tagLen) {
    if (len < tagLen || tagLen == 0) return false;
    for (std::size_t i = 0; i + tagLen <= len; ++i) {
        if (std::memcmp(p + i, tag, tagLen) == 0) return true;
    }
    return false;
}

bool isMpegAudioSync(std::uint8_t b0, std::uint8_t b1) {
    return b0 == 0xFF && (b1 & 0xE0) == 0xE0;
}

// ADTS header: 12-bit sync 0xFFF, layer bits == 00 (layer must be 0 for AAC).
bool looksLikeAdts(const std::uint8_t* hdr, std::size_t len) {
    if (len < 7) return false;
    if (hdr[0] != 0xFF || (hdr[1] & 0xF0) != 0xF0) return false;
    if ((hdr[1] & 0x06) != 0) return false; // layer != 0 means MPEG audio, not ADTS
    const int protectionAbsent = hdr[1] & 0x01;
    const std::size_t minHeader = protectionAbsent ? 7 : 9;
    if (len < minHeader) return false;
    const unsigned sfIndex = (hdr[2] >> 2) & 0x0F;
    const unsigned chanCfg = ((hdr[2] & 0x01) << 2) | ((hdr[3] >> 6) & 0x03);
    if (sfIndex > 12) return false;
    if (chanCfg == 0 || chanCfg > 7) return false;
    const std::size_t frameLen = ((static_cast<std::size_t>(hdr[3] & 0x03)) << 11) |
                                 (static_cast<std::size_t>(hdr[4]) << 3) |
                                 ((hdr[5] >> 5) & 0x07);
    return frameLen >= minHeader;
}

bool isValidMp3Frame(const std::uint8_t* p, std::size_t len) {
    if (len < 4) return false;
    if (!isMpegAudioSync(p[0], p[1])) return false;
    const unsigned versionBits = (p[1] >> 3) & 0x03;
    const unsigned layerBits = (p[1] >> 1) & 0x03;
    const unsigned bitrateIdx = (p[2] >> 4) & 0x0F;
    const unsigned srIdx = (p[2] >> 2) & 0x03;
    if (versionBits == 1 || layerBits == 0 || bitrateIdx == 0 || bitrateIdx == 15 || srIdx == 3) return false;
    return true;
}

AudioContainerKind sniffIsoBmff(const std::uint8_t* hdr, std::size_t len) {
    // ISOBMFF: [size:4]["ftyp":4][major brand:4]... boxes. We scan the leading bytes we
    // have for 'alac' sample entries or 'mp4a' sample entries (stsd sits inside moov,
    // which for streaming files often exceeds the peeked header, so fall back to the
    // major brand when not found).
    const bool hasAlac = containsAscii(hdr, len, "alac", 4);
    if (hasAlac) return AudioContainerKind::M4aAlac;
    const bool hasMp4a = containsAscii(hdr, len, "mp4a", 4);
    if (hasMp4a) return AudioContainerKind::M4aAac;
    // Check ftyp major brand when stsd isn't within the leading window
    if (len >= 12) {
        const std::uint8_t* brand = hdr + 8;
        if (std::memcmp(brand, "M4A ", 4) == 0) return AudioContainerKind::M4aAac;
        if (std::memcmp(brand, "M4B ", 4) == 0) return AudioContainerKind::M4aAac;
    }
    return AudioContainerKind::M4aAac; // default: mp4/m4a treated as AAC container
}

} // namespace

AudioContainerKind detectAudioContainer(const std::uint8_t* hdr, std::size_t len) {
    if (!hdr || len < 4) return AudioContainerKind::Unknown;

    // Skip leading ID3v2 tag to inspect the actual frame payload.
    std::size_t off = 0;
    if (len >= 10 && hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        const std::size_t tagSize = ((static_cast<std::size_t>(hdr[6] & 0x7F) << 21) |
                                     (static_cast<std::size_t>(hdr[7] & 0x7F) << 14) |
                                     (static_cast<std::size_t>(hdr[8] & 0x7F) << 7) |
                                     static_cast<std::size_t>(hdr[9] & 0x7F)) + 10;
        if (tagSize < len) off = tagSize;
    }
    const std::uint8_t* p = hdr + off;
    const std::size_t plen = len - off;

    if (plen >= 4) {
        if (std::memcmp(p, "fLaC", 4) == 0) return AudioContainerKind::Flac;
        if (std::memcmp(p, "RIFF", 4) == 0 && plen >= 12 && std::memcmp(p + 8, "WAVE", 4) == 0) {
            return AudioContainerKind::Wav;
        }
        if (std::memcmp(p, "OggS", 4) == 0) {
            // Ogg: the first page payload starts at offset 27 + segments count.
            if (plen >= 28) {
                const std::size_t segCount = p[26];
                const std::size_t payloadOff = 27 + segCount;
                if (payloadOff + 8 <= plen) {
                    const std::uint8_t* codec = p + payloadOff;
                    if (std::memcmp(codec, "OpusHead", 8) == 0) return AudioContainerKind::OggOpus;
                    if (std::memcmp(codec, "\x01vorbis", 7) == 0) return AudioContainerKind::OggVorbis;
                }
            }
            return AudioContainerKind::OggVorbis;
        }
        if (std::memcmp(p, "FORM", 4) == 0 && plen >= 12 &&
            (std::memcmp(p + 8, "AIFF", 4) == 0 || std::memcmp(p + 8, "AIFC", 4) == 0)) {
            return AudioContainerKind::Aiff;
        }
        if (std::memcmp(p, "MAC ", 4) == 0) return AudioContainerKind::Ape;
        if (std::memcmp(p, "wvpk", 4) == 0) return AudioContainerKind::WavPack;
        if (std::memcmp(p, "DSD ", 4) == 0) return AudioContainerKind::Dsf;
        if (std::memcmp(p, "\x1A\x45\xDF\xA3", 4) == 0) return AudioContainerKind::Mka;
        // ASF/WMA header GUID: 30 26 B2 75 8E 66 CF 11 A6 D9 00 AA 00 62 CE 6C
        static const std::uint8_t kAsfGuid[16] = {
            0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
            0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
        if (plen >= 16 && std::memcmp(p, kAsfGuid, 16) == 0) return AudioContainerKind::Wma;
        if (plen >= 8 && std::memcmp(p + 4, "ftyp", 4) == 0) return sniffIsoBmff(hdr, len);
    }

    // ID3v2-wrapped ADTS or MP3 frames
    if (plen >= 2 && looksLikeAdts(p, plen)) return AudioContainerKind::AdtsAac;
    if (isValidMp3Frame(p, plen)) return AudioContainerKind::Mp3;
    // Plain ADTS without leading ID3
    if (looksLikeAdts(hdr, len)) return AudioContainerKind::AdtsAac;

    // Raw MPEG audio frame fallback: look for a valid MP3 frame anywhere in header window
    for (std::size_t i = 0; i + 4 <= len && i < 512; ++i) {
        if (isValidMp3Frame(hdr + i, len - i)) return AudioContainerKind::Mp3;
    }
    return AudioContainerKind::Unknown;
}

} // namespace folia
