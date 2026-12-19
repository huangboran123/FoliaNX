#pragma once

#include "folia/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace folia {

// Streaming audio format identifier resolved from container magic bytes (not file extension).
enum class AudioContainerKind : std::uint8_t {
    Unknown = 0,
    Mp3,
    Flac,
    Wav,
    OggVorbis,
    OggOpus,
    M4aAac,    // ISOBMFF (mp4/m4a) with AAC audio track
    M4aAlac,   // ISOBMFF (mp4/m4a) with Apple Lossless audio track
    AdtsAac,   // Raw ADTS AAC stream
    Aiff,
    Ape,       // Monkey's Audio (not decoded)
    Wma,
    WavPack,
    Dsf,
    Mka,       // Matroska/WebM (not decoded yet)
};

inline const char* audioContainerKindName(AudioContainerKind k) {
    switch (k) {
        case AudioContainerKind::Mp3:      return "mp3";
        case AudioContainerKind::Flac:     return "flac";
        case AudioContainerKind::Wav:      return "wav";
        case AudioContainerKind::OggVorbis:return "ogg";
        case AudioContainerKind::OggOpus:  return "opus";
        case AudioContainerKind::M4aAac:   return "m4a/aac";
        case AudioContainerKind::M4aAlac:  return "m4a/alac";
        case AudioContainerKind::AdtsAac:  return "aac";
        case AudioContainerKind::Aiff:     return "aiff";
        case AudioContainerKind::Ape:      return "ape";
        case AudioContainerKind::Wma:      return "wma";
        case AudioContainerKind::WavPack:  return "wv";
        case AudioContainerKind::Dsf:      return "dsf";
        case AudioContainerKind::Mka:      return "mka";
        default:                           return "unknown";
    }
}

inline bool audioContainerKindIsSupported(AudioContainerKind k) {
    switch (k) {
        case AudioContainerKind::Mp3:
        case AudioContainerKind::Flac:
        case AudioContainerKind::Wav:
        case AudioContainerKind::OggVorbis:
        case AudioContainerKind::OggOpus:
        case AudioContainerKind::M4aAac:
        case AudioContainerKind::M4aAlac:
        case AudioContainerKind::AdtsAac:
        case AudioContainerKind::Aiff:
            return true;
        default:
            return false;
    }
}

// Random-access byte source backing a demuxed container (source stream OR extracted sample cache).
class DemuxByteSource {
public:
    virtual ~DemuxByteSource() = default;
    virtual bool isAborted() const = 0;
    // Read up to `len` bytes at absolute offset. Returns bytes read (0 on EOF/error).
    virtual std::size_t readAt(std::int64_t offset, std::uint8_t* dst, std::size_t len) = 0;
    virtual std::int64_t size() const = 0;
};

// Streaming pull-style byte source with a 32 KiB internal buffer for demuxers whose demux
// needs small sequential reads (stb_vorbis via custom I/O patch, etc.).
class BufferedSequentialReader {
public:
    explicit BufferedSequentialReader(DemuxByteSource* src) : src_(src) {}

    int readByte() {
        if (pos_ >= len_ && !fill()) return -1;
        return buf_[pos_++];
    }
    // Reads up to `n` bytes; returns count actually read (0 only at EOF/abort).
    std::size_t readUpTo(std::uint8_t* dst, std::size_t n) {
        std::size_t done = 0;
        while (done < n) {
            if (pos_ >= len_ && !fill()) break;
            const std::size_t take = std::min(n - done, len_ - pos_);
            std::memcpy(dst + done, buf_.data() + pos_, take);
            pos_ += take;
            done += take;
        }
        return done;
    }
    bool readBytes(std::uint8_t* dst, std::size_t n) {
        std::size_t done = 0;
        while (done < n) {
            if (pos_ >= len_ && !fill()) return false;
            const std::size_t take = std::min(n - done, len_ - pos_);
            std::memcpy(dst + done, buf_.data() + pos_, take);
            pos_ += take;
            done += take;
        }
        return true;
    }
    bool skipBytes(std::int64_t n) {
        if (n < 0) return false;
        if (n == 0) return true;
        const std::int64_t end = currentOffset() + n;
        return seekAbsolute(end);
    }
    bool seekAbsolute(std::int64_t absOff) {
        if (absOff < 0) return false;
        const std::int64_t total = src_->size();
        if (total >= 0 && absOff > total) absOff = total;
        // Hit inside buffered window
        const std::int64_t winBase = bufBase_;
        if (absOff >= winBase && absOff <= winBase + static_cast<std::int64_t>(len_)) {
            pos_ = static_cast<std::size_t>(absOff - winBase);
            return true;
        }
        bufBase_ = absOff;
        pos_ = 0;
        len_ = 0;
        return true;
    }
    bool seekRelative(std::int64_t delta) { return seekAbsolute(currentOffset() + delta); }
    std::int64_t currentOffset() const { return bufBase_ + static_cast<std::int64_t>(pos_); }
    std::int64_t size() const { return src_->size(); }
    DemuxByteSource* source() { return src_; }

private:
    bool fill() {
        if (!src_ || src_->isAborted()) return false;
        bufBase_ += static_cast<std::int64_t>(len_);
        const std::size_t got = src_->readAt(bufBase_, buf_.data(), buf_.size());
        pos_ = 0;
        len_ = got;
        return got > 0;
    }

    DemuxByteSource* src_ = nullptr;
    std::vector<std::uint8_t> buf_{std::vector<std::uint8_t>(32 * 1024)};
    std::int64_t bufBase_ = 0; // absolute offset of buf_[0]
    std::size_t pos_ = 0;
    std::size_t len_ = 0;
};

// Sniff container kind from leading bytes (needs at least 4 bytes; ideally >= 16).
AudioContainerKind detectAudioContainer(const std::uint8_t* hdr, std::size_t len);

} // namespace folia
