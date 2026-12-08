#pragma once

#include "folia/types.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace folia {

struct AudioCacheStats {
    std::uint64_t usedBytes = 0;
    std::uint32_t limitMb = 512;
    std::uint32_t trackCount = 0;
};

// Shared disk audio cache with configurable cap and LFU+LRU ("least frequently & least recently played")
// eviction. Uses a lightweight zero-DOM TSV index so it operates safely inside folia-sys's 3.0 MiB heap
// while remaining fully shared with standalone FoliaNX.nro.
class AudioCacheManager {
public:
    static constexpr std::uint32_t kDefaultLimitMb = 512;
    static constexpr std::uint32_t kUnlimitedLimitMb = 0xFFFFu;
    static constexpr std::uint32_t kLimitTiersMb[8] = {0, 256, 512, 1024, 2048, 4096, 8192, kUnlimitedLimitMb};

    AudioCacheManager() = default;

    void init(const std::string& cacheRootDir = "sdmc:/switch/FoliaNX/cache");

    // Deterministic FAT32/exFAT-safe ASCII key per (source, trackId, quality)
    static std::string makeKey(SourceId src, const std::string& trackId, AudioQuality quality);
    static std::uint32_t normalizeLimitMb(std::uint32_t mb);
    static std::uint32_t nextLimitTierMb(std::uint32_t currentMb, int dir = 1);
    static std::string formatLimitLabel(std::uint32_t limitMb);

    void setLimitMb(std::uint32_t limitMb);
    std::uint32_t limitMb() const;
    AudioCacheStats stats() const;

    // Protects the currently playing cache entry from eviction or clearAll()
    void setActiveKey(const std::string& key);

    // If a complete cached file exists for `key`, increments playCount, updates lastPlayedAt,
    // persists the index, and returns the local `.dat` path.
    std::optional<std::string> lookupAndTouch(const std::string& key);

    // Returns temporary `.part` path to record a full sequential stream download, or empty if caching is disabled.
    std::string beginPartPath(const std::string& key) const;

    // Returns final `.dat` path for a committed cache entry (empty if not committed).
    std::string committedPath(const std::string& key) const;

    // Atomically promotes a completely downloaded `.part` file into `.dat`, records metadata,
    // and runs LFU+LRU eviction if total size exceeds limitMb_.
    bool commitPartFile(const std::string& key, const std::string& partPath, std::uint64_t finalSize);

    // Safely removes an incomplete `.part` file on early track switch / seek / error.
    void abortPartFile(const std::string& partPath) const;

    // Deletes all cached audio files except the currently playing activeKey_.
    void clearAll();

private:
    struct Entry {
        std::string key;
        std::uint64_t sizeBytes = 0;
        std::uint32_t playCount = 1;
        std::int64_t lastPlayedAt = 0;
        std::int64_t createdAt = 0;
    };

    std::string datPathLocked(const std::string& key) const;
    void loadIndexLocked();
    void saveIndexLocked() const;
    void reconcileDiskLocked();
    void evictIfNeededLocked(const std::string& protectKey);

    mutable std::mutex mutex_;
    bool initialized_ = false;
    std::string rootDir_;
    std::string audioDir_;
    std::string indexPath_;
    std::uint32_t limitMb_ = kDefaultLimitMb;
    std::string activeKey_;
    std::unordered_map<std::string, Entry> entries_;
    std::uint64_t totalBytes_ = 0;
};

// Single-handle simultaneous write + random-access read spool file designed specifically for
// Nintendo Switch Horizon OS (libnx fsdev).
//
// Why this exists:
//   Horizon OS's FS sysmodule acquires an exclusive lock on any file opened with FsOpenMode_Write,
//   causing any second `fopen(path, "rb")` to fail with ResultFsTargetLocked (0x202) until the writer
//   closes. Opening ONE handle with O_RDWR|O_CREAT|O_TRUNC (`FsOpenMode_Read|Write|Append`) allows
//   the background downloader to stream at 100% Wi-Fi speed while the audio decoder reads any offset
//   [0, written) immediately without pausing or waiting for the song to finish caching.
class SharedSpoolFile {
public:
    SharedSpoolFile() = default;
    ~SharedSpoolFile();

    SharedSpoolFile(const SharedSpoolFile&) = delete;
    SharedSpoolFile& operator=(const SharedSpoolFile&) = delete;

    bool openForWriteRead(
        const std::string& path,
        std::size_t writeBufCap = 64 * 1024,
        std::size_t readCacheCap = 32 * 1024);

    // Appends sequential bytes at the end of the spool. Newly appended bytes are readable
    // IMMEDIATELY via readAt() even before flushing to SD card.
    bool append(const std::uint8_t* data, std::size_t len);

    // Flushes any RAM-buffered write bytes to the open file handle.
    bool flush();

    // Thread-safe random-access read of [offset, offset + len) clamped to writtenBytes().
    std::size_t readAt(std::int64_t offset, std::uint8_t* dst, std::size_t len);

    // Atomically flushes, closes `.part`, promotes `.part` -> `.dat` via AudioCacheManager,
    // and immediately reopens `.dat` read-only — all under ioMutex_ so concurrent playback
    // experiences zero gap or glitch. Returns true if promoted to `.dat`.
    bool finishAndPromote(
        AudioCacheManager* cache,
        const std::string& cacheKey,
        const std::string& partPath,
        std::int64_t expectedTotal,
        std::string& promotedPathOut);

    void close();

    bool isOpen() const;
    std::int64_t writtenBytes() const;

private:
    bool openRawLocked(const std::string& path, bool writeCreate);
    void closeRawLocked();
    bool writeRawLocked(std::int64_t offset, const std::uint8_t* data, std::size_t len);
    std::size_t readRawLocked(std::int64_t offset, std::uint8_t* dst, std::size_t len);
    bool flushLocked();

    mutable std::mutex ioMutex_;
#if defined(__SWITCH__) || !defined(_WIN32)
    int fd_ = -1;
#else
    std::FILE* fp_ = nullptr;
#endif
    bool open_ = false;
    bool writable_ = false;
    std::int64_t diskSize_ = 0;
    std::int64_t totalWritten_ = 0;
    std::size_t writeBufCap_ = 64 * 1024;
    std::size_t readCacheCap_ = 32 * 1024;
    std::vector<std::uint8_t> writeBuf_;
    std::int64_t readCacheStart_ = 0;
    std::vector<std::uint8_t> readCache_;
};

} // namespace folia
