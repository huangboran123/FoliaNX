#include "folia/audio_cache.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#if defined(__SWITCH__) || !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace folia {
namespace {

std::int64_t nowUnixSec() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

std::uint64_t fnv1a64(const std::string& s) {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

} // namespace

std::string AudioCacheManager::makeKey(SourceId src, const std::string& trackId, AudioQuality quality) {
    std::string safe;
    safe.reserve(24);
    for (unsigned char c : trackId) {
        if (std::isalnum(c) || c == '_' || c == '-') {
            safe.push_back(static_cast<char>(c));
            if (safe.size() >= 20) break;
        }
    }
    char buf[64];
    const std::uint64_t h = fnv1a64(trackId);
    if (safe.size() == trackId.size() && !safe.empty() && trackId.size() <= 20) {
        std::snprintf(buf, sizeof(buf), "s%d_%s_q%d",
                      static_cast<int>(src), safe.c_str(), static_cast<int>(quality));
    } else {
        std::snprintf(buf, sizeof(buf), "s%d_%s_%08llx_q%d",
                      static_cast<int>(src),
                      safe.empty() ? "t" : safe.c_str(),
                      static_cast<unsigned long long>(h & 0xFFFFFFFFULL),
                      static_cast<int>(quality));
    }
    return buf;
}

std::uint32_t AudioCacheManager::normalizeLimitMb(std::uint32_t mb) {
    if (mb == 0) return 0;
    if (mb >= kUnlimitedLimitMb) return kUnlimitedLimitMb;
    for (std::uint32_t t : kLimitTiersMb) {
        if (t == mb) return t;
    }
    if (mb < 256) return 256;
    if (mb > 8192) return kUnlimitedLimitMb;
    return mb;
}

std::uint32_t AudioCacheManager::nextLimitTierMb(std::uint32_t currentMb, int dir) {
    constexpr int kCount = static_cast<int>(sizeof(kLimitTiersMb) / sizeof(kLimitTiersMb[0]));
    int idx = 2; // Default 512 MB
    for (int i = 0; i < kCount; ++i) {
        if (kLimitTiersMb[i] == currentMb) {
            idx = i;
            break;
        }
    }
    idx = (idx + dir % kCount + kCount) % kCount;
    return kLimitTiersMb[idx];
}

std::string AudioCacheManager::formatLimitLabel(std::uint32_t limitMb) {
    if (limitMb == 0) return "关闭";
    if (limitMb >= kUnlimitedLimitMb) return "无限制";
    if (limitMb >= 1024 && (limitMb % 1024) == 0) {
        return std::to_string(limitMb / 1024) + " GB";
    }
    return std::to_string(limitMb) + " MB";
}

void AudioCacheManager::init(const std::string& cacheRootDir) {
    std::lock_guard<std::mutex> lock(mutex_);
    rootDir_ = cacheRootDir;
    audioDir_ = rootDir_ + "/audio";
    indexPath_ = rootDir_ + "/index.tsv";

    std::error_code ec;
    std::filesystem::create_directories(audioDir_, ec);

    entries_.clear();
    totalBytes_ = 0;
    loadIndexLocked();
    reconcileDiskLocked();
    evictIfNeededLocked("");
    saveIndexLocked();
    initialized_ = true;
}

void AudioCacheManager::setLimitMb(std::uint32_t limitMb) {
    std::lock_guard<std::mutex> lock(mutex_);
    limitMb_ = normalizeLimitMb(limitMb);
    if (!initialized_) return;
    if (limitMb_ == 0) {
        // Keep existing files? Better: honor 0 as disabled & reclaim space cleanly except active track
        evictIfNeededLocked("");
        saveIndexLocked();
        return;
    }
    evictIfNeededLocked("");
    saveIndexLocked();
}

std::uint32_t AudioCacheManager::limitMb() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return limitMb_;
}

AudioCacheStats AudioCacheManager::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    AudioCacheStats st;
    st.usedBytes = totalBytes_;
    st.limitMb = limitMb_;
    st.trackCount = static_cast<std::uint32_t>(entries_.size());
    return st;
}

void AudioCacheManager::setActiveKey(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    activeKey_ = key;
}

std::string AudioCacheManager::datPathLocked(const std::string& key) const {
    return audioDir_ + "/" + key + ".dat";
}

std::optional<std::string> AudioCacheManager::lookupAndTouch(const std::string& key) {
    if (key.empty()) return std::nullopt;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || limitMb_ == 0) return std::nullopt;

    auto it = entries_.find(key);
    if (it == entries_.end()) return std::nullopt;

    const std::string path = datPathLocked(key);
    std::error_code ec;
    const auto fsz = std::filesystem::file_size(path, ec);
    if (ec || fsz < 2048) {
        totalBytes_ = (totalBytes_ >= it->second.sizeBytes) ? (totalBytes_ - it->second.sizeBytes) : 0;
        entries_.erase(it);
        saveIndexLocked();
        return std::nullopt;
    }

    it->second.sizeBytes = static_cast<std::uint64_t>(fsz);
    it->second.playCount = std::min<std::uint32_t>(it->second.playCount + 1, 1000000u);
    it->second.lastPlayedAt = nowUnixSec();
    activeKey_ = key;
    saveIndexLocked();
    return path;
}

std::string AudioCacheManager::beginPartPath(const std::string& key) const {
    if (key.empty()) return {};
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || limitMb_ == 0) return {};
    // Skip recording if already cached cleanly
    if (entries_.find(key) != entries_.end()) return {};
    return audioDir_ + "/" + key + ".part";
}

std::string AudioCacheManager::committedPath(const std::string& key) const {
    if (key.empty()) return {};
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || entries_.find(key) == entries_.end()) return {};
    return datPathLocked(key);
}

bool AudioCacheManager::commitPartFile(const std::string& key, const std::string& partPath, std::uint64_t finalSize) {
    if (key.empty() || partPath.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || limitMb_ == 0) {
        std::remove(partPath.c_str());
        return false;
    }

    const bool unlimited = (limitMb_ >= kUnlimitedLimitMb);
    const std::uint64_t limitBytes = unlimited
        ? UINT64_MAX
        : (static_cast<std::uint64_t>(limitMb_) * 1024ULL * 1024ULL);
    std::error_code ec;
    const auto actualSz = std::filesystem::file_size(partPath, ec);
    if (ec || actualSz < 2048 || (finalSize > 0 && actualSz != finalSize) || (!unlimited && actualSz > limitBytes)) {
        std::remove(partPath.c_str());
        return false;
    }

    const std::string dstPath = datPathLocked(key);
    // Horizon OS / FAT32 rename fails if destination exists; remove destination first
    std::remove(dstPath.c_str());
    if (std::rename(partPath.c_str(), dstPath.c_str()) != 0) {
        std::remove(partPath.c_str());
        return false;
    }

    const std::int64_t now = nowUnixSec();
    auto it = entries_.find(key);
    if (it != entries_.end()) {
        totalBytes_ = (totalBytes_ >= it->second.sizeBytes) ? (totalBytes_ - it->second.sizeBytes) : 0;
        it->second.sizeBytes = static_cast<std::uint64_t>(actualSz);
        it->second.playCount = std::min<std::uint32_t>(it->second.playCount + 1, 1000000u);
        it->second.lastPlayedAt = now;
    } else {
        Entry e;
        e.key = key;
        e.sizeBytes = static_cast<std::uint64_t>(actualSz);
        e.playCount = 1;
        e.lastPlayedAt = now;
        e.createdAt = now;
        entries_.emplace(key, std::move(e));
    }
    totalBytes_ += static_cast<std::uint64_t>(actualSz);
    activeKey_ = key;

    evictIfNeededLocked(key);
    saveIndexLocked();
    return true;
}

void AudioCacheManager::abortPartFile(const std::string& partPath) const {
    if (!partPath.empty()) {
        std::remove(partPath.c_str());
    }
}

void AudioCacheManager::clearAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_) return;

    std::vector<std::string> toErase;
    toErase.reserve(entries_.size());
    for (const auto& kv : entries_) {
        if (!activeKey_.empty() && kv.first == activeKey_) continue;
        std::remove(datPathLocked(kv.first).c_str());
        toErase.push_back(kv.first);
    }
    for (const auto& k : toErase) {
        entries_.erase(k);
    }

    // Also sweep any stray `.part` files
    std::error_code ec;
    for (const auto& de : std::filesystem::directory_iterator(audioDir_, ec)) {
        if (ec) break;
        const std::string name = de.path().filename().string();
        if (name.size() > 5 && name.compare(name.size() - 5, 5, ".part") == 0) {
            std::remove(de.path().string().c_str());
        }
    }

    totalBytes_ = 0;
    for (const auto& kv : entries_) totalBytes_ += kv.second.sizeBytes;
    saveIndexLocked();
}

void AudioCacheManager::loadIndexLocked() {
    std::ifstream ifs(indexPath_);
    if (!ifs) return;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        // Format: key \t sizeBytes \t playCount \t lastPlayedAt \t createdAt
        std::istringstream iss(line);
        std::string key;
        std::uint64_t sz = 0;
        std::uint32_t plays = 1;
        std::int64_t lastAt = 0;
        std::int64_t createdAt = 0;
        if (!std::getline(iss, key, '\t') || key.empty()) continue;
        if (!(iss >> sz >> plays >> lastAt >> createdAt)) continue;

        Entry e;
        e.key = std::move(key);
        e.sizeBytes = sz;
        e.playCount = std::max<std::uint32_t>(1u, plays);
        e.lastPlayedAt = lastAt;
        e.createdAt = createdAt;
        entries_[e.key] = std::move(e);
    }
}

void AudioCacheManager::saveIndexLocked() const {
    if (indexPath_.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(rootDir_, ec);

    const std::string tmpPath = indexPath_ + ".tmp";
    std::FILE* fp = std::fopen(tmpPath.c_str(), "wb");
    if (!fp) return;
    for (const auto& kv : entries_) {
        const Entry& e = kv.second;
        std::fprintf(fp, "%s\t%llu\t%u\t%lld\t%lld\n",
                     e.key.c_str(),
                     static_cast<unsigned long long>(e.sizeBytes),
                     static_cast<unsigned>(e.playCount),
                     static_cast<long long>(e.lastPlayedAt),
                     static_cast<long long>(e.createdAt));
    }
    std::fclose(fp);
    std::remove(indexPath_.c_str());
    std::rename(tmpPath.c_str(), indexPath_.c_str());
}

void AudioCacheManager::reconcileDiskLocked() {
    std::error_code ec;
    std::unordered_map<std::string, std::uint64_t> diskFiles;

    for (const auto& de : std::filesystem::directory_iterator(audioDir_, ec)) {
        if (ec) break;
        if (!de.is_regular_file(ec)) continue;
        const std::string name = de.path().filename().string();
        if (name.size() > 5 && name.compare(name.size() - 5, 5, ".part") == 0) {
            // Clean up leftover partial downloads from previous crashes / power-offs
            std::remove(de.path().string().c_str());
            continue;
        }
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".dat") == 0) {
            const std::string key = name.substr(0, name.size() - 4);
            const auto fsz = de.file_size(ec);
            if (ec || fsz < 2048) {
                std::remove(de.path().string().c_str());
                continue;
            }
            diskFiles[key] = static_cast<std::uint64_t>(fsz);
        }
    }

    // Remove index entries missing on disk, refresh sizes for existing ones
    for (auto it = entries_.begin(); it != entries_.end(); ) {
        auto dit = diskFiles.find(it->first);
        if (dit == diskFiles.end()) {
            it = entries_.erase(it);
        } else {
            it->second.sizeBytes = dit->second;
            diskFiles.erase(dit);
            ++it;
        }
    }

    // Remove unindexed orphan `.dat` files so SD card space never leaks
    for (const auto& kv : diskFiles) {
        std::remove(datPathLocked(kv.first).c_str());
    }

    totalBytes_ = 0;
    for (const auto& kv : entries_) totalBytes_ += kv.second.sizeBytes;
}

void AudioCacheManager::evictIfNeededLocked(const std::string& protectKey) {
    if (limitMb_ >= kUnlimitedLimitMb) {
        return;
    }
    const std::uint64_t limitBytes = static_cast<std::uint64_t>(limitMb_) * 1024ULL * 1024ULL;
    if (limitBytes == 0) {
        // Caching disabled: clear non-active entries cleanly
        std::vector<std::string> drop;
        for (const auto& kv : entries_) {
            if (kv.first == activeKey_ || (!protectKey.empty() && kv.first == protectKey)) continue;
            std::remove(datPathLocked(kv.first).c_str());
            drop.push_back(kv.first);
        }
        for (const auto& k : drop) entries_.erase(k);
        totalBytes_ = 0;
        for (const auto& kv : entries_) totalBytes_ += kv.second.sizeBytes;
        return;
    }

    if (totalBytes_ <= limitBytes) return;

    // Target 90% of limit to provide hysteresis and avoid evicting on every single track
    const std::uint64_t targetBytes = (limitBytes * 9ULL) / 10ULL;

    std::vector<const Entry*> candidates;
    candidates.reserve(entries_.size());
    for (const auto& kv : entries_) {
        if (kv.first == activeKey_ || (!protectKey.empty() && kv.first == protectKey)) continue;
        candidates.push_back(&kv.second);
    }

    // Eviction priority: Least Frequently Played (playCount ASC) -> Least Recently Played (lastPlayedAt ASC) -> Largest first
    std::sort(candidates.begin(), candidates.end(), [](const Entry* a, const Entry* b) {
        if (a->playCount != b->playCount) return a->playCount < b->playCount;
        if (a->lastPlayedAt != b->lastPlayedAt) return a->lastPlayedAt < b->lastPlayedAt;
        return a->sizeBytes > b->sizeBytes;
    });

    std::vector<std::string> evictedKeys;
    for (const Entry* cand : candidates) {
        if (totalBytes_ <= targetBytes) break;
        std::remove(datPathLocked(cand->key).c_str());
        totalBytes_ = (totalBytes_ >= cand->sizeBytes) ? (totalBytes_ - cand->sizeBytes) : 0;
        evictedKeys.push_back(cand->key);
    }
    for (const auto& k : evictedKeys) {
        entries_.erase(k);
    }
}

SharedSpoolFile::~SharedSpoolFile() {
    close();
}

bool SharedSpoolFile::openRawLocked(const std::string& path, bool writeCreate) {
    closeRawLocked();
#if defined(__SWITCH__) || !defined(_WIN32)
    const int flags = writeCreate ? (O_RDWR | O_CREAT | O_TRUNC) : O_RDONLY;
    fd_ = ::open(path.c_str(), flags, 0644);
    return fd_ >= 0;
#else
    fp_ = std::fopen(path.c_str(), writeCreate ? "w+b" : "rb");
    if (!fp_) return false;
    std::setvbuf(fp_, nullptr, _IONBF, 0);
    return true;
#endif
}

void SharedSpoolFile::closeRawLocked() {
#if defined(__SWITCH__) || !defined(_WIN32)
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#else
    if (fp_) {
        std::fclose(fp_);
        fp_ = nullptr;
    }
#endif
}

bool SharedSpoolFile::writeRawLocked(std::int64_t offset, const std::uint8_t* data, std::size_t len) {
    if (len == 0) return true;
#if defined(__SWITCH__) || !defined(_WIN32)
    if (fd_ < 0) return false;
    if (::lseek(fd_, static_cast<off_t>(offset), SEEK_SET) < 0) return false;
    std::size_t done = 0;
    while (done < len) {
        const ssize_t n = ::write(fd_, data + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
#else
    if (!fp_) return false;
    std::clearerr(fp_);
    if (std::fseek(fp_, static_cast<long>(offset), SEEK_SET) != 0) return false;
    return std::fwrite(data, 1, len, fp_) == len;
#endif
}

std::size_t SharedSpoolFile::readRawLocked(std::int64_t offset, std::uint8_t* dst, std::size_t len) {
    if (len == 0 || !dst) return 0;
#if defined(__SWITCH__) || !defined(_WIN32)
    if (fd_ < 0) return 0;
    if (::lseek(fd_, static_cast<off_t>(offset), SEEK_SET) < 0) return 0;
    std::size_t done = 0;
    while (done < len) {
        const ssize_t n = ::read(fd_, dst + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        done += static_cast<std::size_t>(n);
    }
    return done;
#else
    if (!fp_) return 0;
    std::clearerr(fp_);
    if (std::fseek(fp_, static_cast<long>(offset), SEEK_SET) != 0) return 0;
    return std::fread(dst, 1, len, fp_);
#endif
}

bool SharedSpoolFile::flushLocked() {
    if (writeBuf_.empty()) return true;
    if (!open_ || !writable_) return false;
    if (!writeRawLocked(diskSize_, writeBuf_.data(), writeBuf_.size())) {
        return false;
    }
    diskSize_ += static_cast<std::int64_t>(writeBuf_.size());
    writeBuf_.clear();
    totalWritten_ = diskSize_;
    return true;
}

bool SharedSpoolFile::openForWriteRead(
    const std::string& path,
    std::size_t writeBufCap,
    std::size_t readCacheCap) {
    std::lock_guard<std::mutex> lock(ioMutex_);
    closeRawLocked();
    open_ = false;
    writable_ = false;
    diskSize_ = 0;
    totalWritten_ = 0;
    writeBuf_.clear();
    readCache_.clear();
    readCacheStart_ = 0;

    if (path.empty()) return false;
    if (!openRawLocked(path, true)) return false;

    writeBufCap_ = std::max<std::size_t>(4096, writeBufCap);
    readCacheCap_ = std::max<std::size_t>(4096, readCacheCap);
    writeBuf_.reserve(writeBufCap_);
    open_ = true;
    writable_ = true;
    return true;
}

bool SharedSpoolFile::append(const std::uint8_t* data, std::size_t len) {
    if (len == 0) return true;
    if (!data) return false;
    std::lock_guard<std::mutex> lock(ioMutex_);
    if (!open_ || !writable_) return false;

    std::size_t off = 0;
    while (off < len) {
        const std::size_t rem = len - off;
        if (!writeBuf_.empty() && writeBuf_.size() + rem > writeBufCap_) {
            if (!flushLocked()) return false;
        }
        if (writeBuf_.empty() && rem >= writeBufCap_) {
            // Write in bounded chunks (<= writeBufCap_) so concurrent audio reads never wait long on ioMutex_
            const std::size_t chunk = std::min(rem, writeBufCap_);
            if (!writeRawLocked(diskSize_, data + off, chunk)) return false;
            diskSize_ += static_cast<std::int64_t>(chunk);
            totalWritten_ = diskSize_;
            off += chunk;
        } else {
            const std::size_t take = std::min(rem, writeBufCap_ - writeBuf_.size());
            writeBuf_.insert(writeBuf_.end(), data + off, data + off + take);
            totalWritten_ = diskSize_ + static_cast<std::int64_t>(writeBuf_.size());
            off += take;
        }
    }
    return true;
}

bool SharedSpoolFile::flush() {
    std::lock_guard<std::mutex> lock(ioMutex_);
    return flushLocked();
}

std::size_t SharedSpoolFile::readAt(std::int64_t offset, std::uint8_t* dst, std::size_t len) {
    if (!dst || len == 0 || offset < 0) return 0;
    std::lock_guard<std::mutex> lock(ioMutex_);
    if (!open_ || offset >= totalWritten_) return 0;

    const std::size_t want = std::min<std::size_t>(
        len, static_cast<std::size_t>(totalWritten_ - offset));
    std::size_t totalGot = 0;

    while (totalGot < want) {
        const std::int64_t cur = offset + static_cast<std::int64_t>(totalGot);
        const std::size_t rem = want - totalGot;

        // 1. Hot RAM staging buffer [diskSize_, totalWritten_): zero SD I/O!
        if (cur >= diskSize_) {
            const std::size_t wbOff = static_cast<std::size_t>(cur - diskSize_);
            if (wbOff >= writeBuf_.size()) break;
            const std::size_t n = std::min(rem, writeBuf_.size() - wbOff);
            std::memcpy(dst + totalGot, writeBuf_.data() + wbOff, n);
            totalGot += n;
            continue;
        }

        // 2. RAM sequential read-ahead window inside [0, diskSize_)
        if (!readCache_.empty() &&
            cur >= readCacheStart_ &&
            cur < readCacheStart_ + static_cast<std::int64_t>(readCache_.size())) {
            const std::size_t rcOff = static_cast<std::size_t>(cur - readCacheStart_);
            const std::size_t n = std::min(rem, readCache_.size() - rcOff);
            std::memcpy(dst + totalGot, readCache_.data() + rcOff, n);
            totalGot += n;
            continue;
        }

        // 3. Direct read from the single shared handle [0, diskSize_)
        const std::size_t diskAvail = static_cast<std::size_t>(diskSize_ - cur);
        if (rem >= readCacheCap_) {
            const std::size_t toRead = std::min(rem, diskAvail);
            const std::size_t got = readRawLocked(cur, dst + totalGot, toRead);
            if (got == 0) break;
            totalGot += got;
        } else {
            const std::size_t toFill = std::min(readCacheCap_, diskAvail);
            readCache_.resize(toFill);
            const std::size_t got = readRawLocked(cur, readCache_.data(), toFill);
            readCache_.resize(got);
            readCacheStart_ = cur;
            if (got == 0) break;
            const std::size_t n = std::min(rem, got);
            std::memcpy(dst + totalGot, readCache_.data(), n);
            totalGot += n;
        }
    }

    return totalGot;
}

bool SharedSpoolFile::finishAndPromote(
    AudioCacheManager* cache,
    const std::string& cacheKey,
    const std::string& partPath,
    std::int64_t expectedTotal,
    std::string& promotedPathOut) {
    promotedPathOut.clear();
    std::lock_guard<std::mutex> lock(ioMutex_);
    if (!open_) return false;

    const bool flushedOk = flushLocked();
    const std::int64_t finalWritten = diskSize_;
    writeBuf_.clear();
    writeBuf_.shrink_to_fit();
    writable_ = false;

    // Release the single open handle BEFORE rename so Horizon OS fsdev rename succeeds 100%!
    closeRawLocked();

    const bool validFull = flushedOk &&
        ((expectedTotal > 0 && finalWritten == expectedTotal) ||
         (expectedTotal <= 0 && finalWritten >= 2048));

    bool promoted = false;
    if (validFull && cache && !cacheKey.empty() && !partPath.empty()) {
        if (cache->commitPartFile(cacheKey, partPath, static_cast<std::uint64_t>(finalWritten))) {
            const std::string dstPath = cache->committedPath(cacheKey);
            if (!dstPath.empty() && openRawLocked(dstPath, false)) {
                promotedPathOut = dstPath;
                promoted = true;
            }
        }
    }

    if (!promoted && !partPath.empty()) {
        // If promotion was skipped (e.g. cap changed), keep reading `.part` cleanly until track ends
        openRawLocked(partPath, false);
    }

#if defined(__SWITCH__) || !defined(_WIN32)
    open_ = (fd_ >= 0);
#else
    open_ = (fp_ != nullptr);
#endif
    totalWritten_ = diskSize_ = finalWritten;
    return promoted;
}

void SharedSpoolFile::close() {
    std::lock_guard<std::mutex> lock(ioMutex_);
    closeRawLocked();
    open_ = false;
    writable_ = false;
    diskSize_ = 0;
    totalWritten_ = 0;
    writeBuf_.clear();
    writeBuf_.shrink_to_fit();
    readCache_.clear();
    readCache_.shrink_to_fit();
    readCacheStart_ = 0;
}

bool SharedSpoolFile::isOpen() const {
    std::lock_guard<std::mutex> lock(ioMutex_);
    return open_;
}

std::int64_t SharedSpoolFile::writtenBytes() const {
    std::lock_guard<std::mutex> lock(ioMutex_);
    return totalWritten_;
}

} // namespace folia
